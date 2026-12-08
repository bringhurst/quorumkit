#include <unistd.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "quorumkit/braft/driver.hpp"

namespace {

namespace raft = quorumkit::braft;

void Check(bool ok, const char* what) {
  if (!ok) {
    throw std::runtime_error(what);
  }
}

void Check(std::error_code ec, const char* what) {
  if (ec) {
    throw std::system_error(ec, what);
  }
}

class Cluster {
 public:
  Cluster(uint32_t seed, std::vector<std::string>& trace) : trace_(trace), random_(seed), seed_(seed) {
    auto path = (std::filesystem::temp_directory_path() / "quorumkit-sim.XXXXXX").string();
    Check(mkdtemp(path.data()) != nullptr, "create simulation directory");
    root_ = std::move(path);
  }

  ~Cluster() {
    for (auto& node : nodes_) {
      node.driver.reset();
    }

    std::error_code ignored;
    std::filesystem::remove_all(root_, ignored);
  }

  void Run() {
    const std::vector<std::string> initial{peers_[0], peers_[1], peers_[2]};
    for (std::size_t i = 0; i < initial.size(); ++i) {
      Open(i, initial);
    }

    std::optional<std::size_t> first;
    Until([&] { return (first = Leader()).has_value(); });
    Submit(*first, "before");
    Until([&] { return Applied("before", 0) && Applied("before", 1) && Applied("before", 2); });

    const auto epoch = View(*first);
    auto with_witness = initial;
    with_witness.push_back("127.0.0.1:5000:1:1");
    Check(nodes_[*first].driver->ChangeVoters(now_, epoch.status.hard_state.term, with_witness) ==
              std::errc::invalid_argument,
          "witness admitted into the voter set");
    Check(!View(*first).changing_voters, "witness started a voter change");

    auto unavailable = initial;
    unavailable.push_back(peers_[3]);
    Check(nodes_[*first].driver->ChangeVoters(now_, epoch.status.hard_state.term, unavailable), "start catch-up");
    Check(View(*first).changing_voters, "catch-up did not start");
    Send(*first);
    Until([&] { return !View(*first).changing_voters; });
    const auto expired = View(*first);
    Check(expired.leader_ready && expired.status.hard_state.term == epoch.status.hard_state.term,
          "the leader stepped down during catch-up");
    Check(expired.configuration_index == epoch.configuration_index && expired.voters.peers == initial,
          "expired catch-up changed the configuration");

    isolated_ = *first;
    Trace(*first, "isolate");
    Submit(*first, "uncommitted");
    // Let the isolated leader time out with the conflicting suffix on disk.
    Until([&] { return !View(*first).leader_ready; });
    Stop(*first);
    const auto [segment, clean_size] = TearOpenTail(*first);

    std::optional<std::size_t> second;
    Until([&] { return (second = Leader()).has_value(); });
    Check(first != second, "minority leader survived isolation");
    Submit(*second, "after");
    Until([&] { return Applied("after", *second); });

    isolated_.reset();
    Trace(*first, "heal");
    Open(*first, initial);
    Check(std::filesystem::file_size(segment) == clean_size, "recovery did not trim the torn header");
    Until([&] { return Applied("after", *first); });
    Check(Applied("before", *first) && !Applied("uncommitted", *first), "restart did not repair the suffix");

    constexpr std::size_t learner = 3;
    Open(learner, {});
    auto target = initial;
    target[*first] = peers_[learner];
    std::ranges::sort(target);
    InterruptCatchUp(*second, learner, target);
    Check(nodes_[*second].driver->ChangeVoters(now_, View(*second).status.hard_state.term, target), "replace voter");
    Send(*second);
    Until([&] {
      auto view = View(learner);
      return view.voters.peers == target && !view.changing_voters && Applied("after", learner);
    });
    Check(Applied("before", learner), "learner missed committed data");

    Submit(*second, "new configuration");
    Until([&] { return Applied("new configuration", learner); });

    const auto term = View(*second).status.hard_state.term;
    Check(nodes_[*second].driver->TransferLeadership(now_, term, peers_[learner]), "transfer to the new voter");
    Send(*second);
    Until([&] { return View(learner).leader_ready; });
    Check(Leader() == learner && View(learner).status.hard_state.term > term, "transfer did not establish a new term");

    Submit(learner, "after transfer");
    Until([&] { return Applied("after transfer", *second); });
    RecoverJointChange(learner, initial);
  }

 private:
  struct Node {
    uint64_t generation = 0;
    std::unique_ptr<raft::Driver> driver;
    std::vector<std::string> applied;
  };

  void InterruptCatchUp(std::size_t leader, std::size_t learner, const std::vector<std::string>& voters) {
    const auto before = View(leader);
    slow_replies_ = std::pair{learner, before.committed};
    Check(nodes_[leader].driver->ChangeVoters(now_, before.status.hard_state.term, voters), "start replacement");
    Send(leader);
    Until([&] { return View(learner).status.last_log.index >= before.committed; });
    Check(View(leader).changing_voters, "replacement stopped before the learner restarted");
    Check(View(leader).configuration_index == before.configuration_index, "learner entered the configuration early");

    const auto learner_tip = View(learner).status.last_log;
    Stop(learner);
    Until([&] { return !View(leader).changing_voters; });
    const auto expired = View(leader);
    Check(expired.leader_ready && expired.status.hard_state.term == before.status.hard_state.term,
          "replacement interrupted leadership");
    Check(expired.configuration_index == before.configuration_index && expired.voters.peers == before.voters.peers,
          "interrupted replacement changed the configuration");

    Open(learner, {});
    Check(View(learner).status.last_log.index == learner_tip.index &&
              View(learner).status.last_log.term == learner_tip.term,
          "learner lost its durable tip after restart");
    slow_replies_.reset();
  }

  void RecoverJointChange(std::size_t leader, const std::vector<std::string>& voters) {
    const auto before = View(leader);
    Check(nodes_[leader].driver->ChangeVoters(now_, before.status.hard_state.term, voters), "restore original voters");
    Send(leader);
    Until([&] {
      const auto view = View(leader);
      return view.configuration_index == before.status.last_log.index + 2 &&
             view.committed + 1 == view.configuration_index;
    });

    // The leader committed the joint record and wrote the final record. Drop
    // its outstanding sends before the final record can reach a new quorum.
    const auto joint = View(leader).committed;
    Trace(leader, "crash after joint commit " + std::to_string(joint));
    isolated_ = leader;
    Stop(leader);

    std::optional<std::size_t> restart;
    for (std::size_t i = 0; i < voters.size(); ++i) {
      if (View(i).configuration_index == joint) {
        restart = i;
        break;
      }
    }

    Check(restart.has_value(), "joint voter missing after the leader stopped");
    Stop(*restart);
    Open(*restart, {});
    const auto recovered = View(*restart);
    Check(recovered.configuration_index == joint && recovered.voters.peers == voters &&
              recovered.voters.old_peers == before.voters.peers,
          "restart lost the joint configuration");

    std::optional<std::size_t> successor;
    Until([&] {
      successor = Leader();
      if (!successor) {
        return false;
      }

      const auto view = View(*successor);
      return view.voters.peers == voters && !view.changing_voters && view.committed > joint;
    });
    Check(View(*successor).status.hard_state.term > before.status.hard_state.term, "finish the change in a new term");

    Submit(*successor, "after joint recovery");
    Until([&] {
      return Applied("after joint recovery", 0) && Applied("after joint recovery", 1) &&
             Applied("after joint recovery", 2);
    });
  }

  void Open(std::size_t i, std::vector<std::string> voters) {
    auto path = root_ / peers_[i];
    std::filesystem::create_directories(path / "raft_meta");
    std::filesystem::create_directories(path / "log");

    auto& node = nodes_[i];
    ++node.generation;
    std::error_code ec;
    node.driver = raft::Driver::Open(
        {.data_directory = path,
         .group_id = "main",
         .local_peer = peers_[i],
         .snapshot_voters = {.peers = std::move(voters), .old_peers = {}}},
        {.election_timeout_ms = 120,
         .election_jitter_ms = 100,
         .heartbeat_ms = 20,
         .seed = seed_,
         .voter_catchup_timeout_ms = 300},
        now_,
        [this, i](uint64_t index, const raft::StoredLogRecord& entry) {
          auto [it, inserted] = committed_.try_emplace(index, entry);
          const auto& known = it->second;
          Check(inserted || (known.type == entry.type && known.term == entry.term && known.payload == entry.payload),
                "replicas applied different entries at the same position");
          if (entry.type == raft::EntryType::kData) {
            nodes_[i].applied.push_back(entry.payload);
          }

          Trace(i, "apply " + std::to_string(index));
          return std::error_code{};
        },
        ec);
    Check(ec, "open replica");
    Trace(i, "open generation " + std::to_string(node.generation));
    CheckLeaders();
  }

  void Stop(std::size_t i) {
    auto& node = nodes_[i];
    node.driver.reset();
    node.applied.clear();
    Trace(i, "stop");
  }

  std::pair<std::filesystem::path, uintmax_t> TearOpenTail(std::size_t i) {
    for (const auto& entry : std::filesystem::directory_iterator(root_ / peers_[i] / "log")) {
      const auto& path = entry.path();
      if (!path.filename().string().starts_with("log_inprogress_")) {
        continue;
      }

      const auto size = entry.file_size();
      constexpr std::size_t header_bytes = 24;
      const std::string partial_header(1 + random_() % (header_bytes - 1), '\0');
      std::ofstream out(path, std::ios::binary | std::ios::app);
      out.write(partial_header.data(), static_cast<std::streamsize>(partial_header.size()));
      out.close();
      Check(static_cast<bool>(out), "write torn header");
      Trace(i, "torn header " + std::to_string(partial_header.size()));
      return {path, size};
    }

    throw std::runtime_error("no open segment at crash");
  }

  bool Applied(const std::string& payload, std::size_t i) const {
    const auto& applied = nodes_[i].applied;
    return std::ranges::find(applied, payload) != applied.end();
  }

  raft::ReplicaView View(std::size_t i) const {
    raft::ReplicaView view;
    Check(nodes_[i].driver->GetView(view), "read replica view");
    return view;
  }

  void CheckLeaders() {
    for (std::size_t i = 0; i < nodes_.size(); ++i) {
      if (!nodes_[i].driver) {
        continue;
      }

      const auto status = View(i).status;
      if (status.role != QUORUMKIT_LEADER) {
        continue;
      }

      const auto term = status.hard_state.term;
      const auto [owner, inserted] = leaders_.try_emplace(term, i);
      if (inserted || owner->second != i) {
        Trace(i, "leader term " + std::to_string(term));
      }

      Check(owner->second == i, "two leaders in the same term");
    }
  }

  std::optional<std::size_t> Leader() const {
    std::optional<std::size_t> leader;
    uint64_t term = 0;
    for (std::size_t i = 0; i < nodes_.size(); ++i) {
      if (!nodes_[i].driver) {
        continue;
      }

      const auto view = View(i);
      if (view.leader_ready && view.status.hard_state.term > term) {
        leader = i;
        term = view.status.hard_state.term;
      }
    }

    return leader;
  }

  void Submit(std::size_t i, std::string_view payload) {
    quorumkit::LogPosition position;
    Check(nodes_[i].driver->Submit(now_, View(i).status.hard_state.term, payload, position), "submit proposal");
    Trace(i, "submit " + std::to_string(position.index));
    Send(i);
  }

  bool Connected(std::size_t a, std::size_t b) const { return (isolated_ == a) == (isolated_ == b); }

  void Send(std::size_t i) {
    CheckLeaders();
    for (auto& request : nodes_[i].driver->TakeRequests()) {
      const auto target = std::ranges::find(peers_, request.token.peer);
      Check(target != peers_.end(), "unknown destination");
      const auto j = static_cast<std::size_t>(target - peers_.begin());
      const auto generation = nodes_[j].generation;
      const auto id = std::to_string(++rpc_id_);
      const auto delay = Delay();
      Trace(i, "send " + id + " method " + std::to_string(static_cast<int>(request.token.method)) + " term " +
                   std::to_string(request.token.term) + " to " + peers_[j] + " delay " + std::to_string(delay));
      const auto complete = [this, i, id, generation = nodes_[i].generation, token = request.token](auto reply) {
        auto& sender = nodes_[i];
        if (!sender.driver || sender.generation != generation) {
          Trace(i, "discard reply " + id + " sender stopped or reopened");
          return;
        }

        Trace(i, (reply ? "deliver reply " : "timeout ") + id);
        Check(sender.driver->Complete(now_, token, std::move(reply)), "complete RPC");
        Send(i);
      };

      events_.emplace(now_ + delay, [this, i, j, id, generation, request = std::move(request), complete] {
        auto& target = nodes_[j];
        if (!target.driver || target.generation != generation || !Connected(i, j)) {
          Trace(j, "drop request " + id + (Connected(i, j) ? " target stopped or reopened" : " partition"));
          events_.emplace(now_ + 25, [complete] { complete(std::optional<raft::RpcPacket>{}); });
          return;
        }

        raft::RpcPacket reply;
        Trace(j, "deliver request " + id);
        Check(target.driver->Receive(now_, request.token.method, request.packet, reply), "deliver RPC");
        Send(j);
        const bool slow =
            slow_replies_ && slow_replies_->first == j && View(j).status.last_log.index >= slow_replies_->second;
        const auto reply_delay = Delay() + (slow ? 500 : 0);
        Trace(j, "send reply " + id + " delay " + std::to_string(reply_delay));
        events_.emplace(now_ + reply_delay, [this, i, j, id, complete, reply = std::move(reply)] {
          if (!Connected(i, j)) {
            Trace(i, "drop reply " + id + " partition");
            complete(std::optional<raft::RpcPacket>{});
          } else {
            complete(std::optional{reply});
          }
        });
      });
    }
  }

  raft::TimeMs Delay() { return 1 + random_() % 7; }

  template <typename Ready>
  void Until(Ready ready) {
    const auto deadline = now_ + 3000;
    while (!ready()) {
      Check(now_ < deadline, "simulation timed out");
      ++now_;

      while (!events_.empty() && events_.begin()->first <= now_) {
        auto event = events_.extract(events_.begin());
        event.mapped()();
      }

      for (std::size_t i = 0; i < nodes_.size(); ++i) {
        auto& node = nodes_[i];
        if (!node.driver) {
          continue;
        }

        const auto due = node.driver->NextDeadline();
        if (due && *due <= now_) {
          Check(node.driver->Tick(now_), "tick replica");
          Send(i);
        }
      }
    }
  }

  void Trace(std::size_t i, const std::string& event) {
    trace_.push_back(std::to_string(now_) + " " + peers_[i] + " " + event);
  }

  const std::array<std::string, 4> peers_{"a", "b", "c", "d"};
  std::array<Node, 4> nodes_;
  std::map<uint64_t, raft::StoredLogRecord> committed_;
  std::map<uint64_t, std::size_t> leaders_;
  std::multimap<raft::TimeMs, std::function<void()>> events_;
  std::optional<std::size_t> isolated_;
  std::optional<std::pair<std::size_t, uint64_t>> slow_replies_;
  std::vector<std::string>& trace_;
  std::minstd_rand random_;
  uint32_t seed_;
  raft::TimeMs now_ = 0;
  uint64_t rpc_id_ = 0;
  std::filesystem::path root_;
};

}  // namespace

int main(int argc, char** argv) {
  uint32_t seed = 1;
  bool print_trace = false;
  bool have_seed = false;
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg(argv[i]);
    if (arg == "--trace" && !print_trace) {
      print_trace = true;
      continue;
    }

    const auto result = std::from_chars(arg.data(), arg.data() + arg.size(), seed);
    if (have_seed || result.ec != std::errc{} || result.ptr != arg.data() + arg.size()) {
      std::cerr << "Usage: quorumkit_driver_simulation [seed] [--trace]\n";
      return 2;
    }

    have_seed = true;
  }

  std::vector<std::string> trace;
  int run = 1;
  try {
    Cluster(seed, trace).Run();
    const auto first = std::exchange(trace, {});
    ++run;
    Cluster(seed, trace).Run();
    Check(first == trace, "same seed produced different traces");
    std::cout << "Seed " << seed << ": " << trace.size() << " trace events\n";
    if (print_trace) {
      for (const auto& entry : trace) {
        std::cout << entry << '\n';
      }
    }
  } catch (const std::exception& error) {
    std::cerr << "Seed " << seed << " run " << run << ": " << error.what() << '\n';
    constexpr std::size_t kRecentEvents = 80;
    const auto start = print_trace || trace.size() <= kRecentEvents ? 0 : trace.size() - kRecentEvents;
    std::cerr << "Events " << start << ".." << trace.size() << '\n';
    for (std::size_t i = start; i < trace.size(); ++i) {
      std::cerr << trace[i] << '\n';
    }

    return 1;
  }
}
