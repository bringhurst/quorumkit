#ifndef QUORUMKIT_BRAFT_TESTS_SIMULATION_HPP
#define QUORUMKIT_BRAFT_TESTS_SIMULATION_HPP

#include <unistd.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

#include "quorumkit/braft/append_entries.hpp"
#include "quorumkit/braft/driver.hpp"
#include "quorumkit/braft/snapshot_files.hpp"
#include "register_history.hpp"
#include "snapshot_ranges.hpp"

namespace simulation {

namespace raft = quorumkit::braft;

inline void Check(bool ok, const char* what) {
  if (!ok) {
    throw std::runtime_error(what);
  }
}

inline void Check(std::error_code ec, const char* what) {
  if (ec) {
    throw std::system_error(ec, what);
  }
}

using History = raft::test::RegisterHistory;

// A held event owns its packet or stage. Arming a gate spends no random
// draws. Releasing it consumes the event before running any callbacks.
class Hold {
 public:
  void Arm(std::size_t peer) {
    Check(!pending(), "previous event still held");
    peer_ = peer;
  }

  bool Matches(std::size_t peer) const { return peer_ == peer; }
  bool ready() const { return static_cast<bool>(event_); }
  bool pending() const { return peer_ || ready(); }

  void Capture(std::size_t peer, std::function<void()> event) {
    Check(Matches(peer) && !ready(), "unexpected held event");
    peer_.reset();
    event_ = std::move(event);
  }

  void Release() {
    Check(ready(), "missing held event");
    auto event = std::exchange(event_, {});
    event();
  }

 private:
  std::optional<std::size_t> peer_;
  std::function<void()> event_;
};

class Cluster {
 public:
  Cluster(uint32_t seed, std::vector<std::string>& trace, bool interrupt_cut, bool pipeline, bool disjoint)
      : peers_(disjoint ? std::vector<std::string>{"a", "b", "c", "d", "e", "f"}
                        : std::vector<std::string>{"a", "b", "c", "d"}),
        nodes_(peers_.size()),
        trace_(trace),
        random_(seed),
        seed_(seed),
        interrupt_cut_(interrupt_cut),
        pipeline_(pipeline) {
    auto path = (std::filesystem::temp_directory_path() / "quorumkit-sim.XXXXXX").string();
    Check(mkdtemp(path.data()) != nullptr, "create simulation directory");
    root_ = std::move(path);
  }

  ~Cluster() {
    completion_ = {};
    install_reply_ = {};
    events_.clear();
    for (auto& node : nodes_) {
      node.driver.reset();
    }

    std::error_code ignored;
    std::filesystem::remove_all(root_, ignored);
  }

  void Run();
  void RunDisjointVoterHandoff();
  void RunCompetingVoterChanges();
  void RunClientHistory();
  enum class CatchUp { kInline, kHeldReply, kRanges };
  void RunSnapshotCatchUp(CatchUp mode);
  void RunFaults();

 private:
  static constexpr auto kSnapshotAddress = "127.0.0.1:5000";
  static constexpr auto kSnapshotPayload = "commands";

  struct SegmentCut {
    std::size_t follower;
    quorumkit::raft::LogPosition old_tip;
    uint64_t committed;
  };

  struct ClientProposal {
    History::Id id;
    uint64_t term;
    std::string payload;
  };

  using PendingRead = std::variant<quorumkit::raft::ReadBarrier, quorumkit::raft::ReadQuorum>;

  struct Node {
    uint64_t generation = 0;
    uint64_t applied_index = 0;
    uint64_t configuration_index = 0;
    unsigned restores = 0;
    std::unique_ptr<raft::Driver> driver;
    std::vector<std::string> applied;
    std::map<uint64_t, ClientProposal> writes;
    std::map<History::Id, PendingRead> reads;
  };

  void ReturnToOldVoters(std::size_t leader, const std::vector<std::string>& initial) {
    CaptureSnapshot(leader);
    const auto checkpoint = View(leader).snapshot.index;
    const auto term = View(leader).status.hard_state.term;
    disconnected_ = {};
    Trace(leader, "heal and add the original voters back");
    Check(nodes_[leader].driver->ChangeVoters(now_, term, initial), "restore the original voter set");
    Send(leader);
    Until([&] {
      for (std::size_t i = 0; i < initial.size(); ++i) {
        const auto view = View(i);
        if (view.voters.peers != initial || !view.voters.old_peers.empty() || view.configuration_index <= checkpoint ||
            view.applied < view.configuration_index) {
          return false;
        }
      }

      return true;
    });

    for (std::size_t i = 0; i < initial.size(); ++i) {
      Check(View(i).snapshot.index == checkpoint && nodes_[i].restores == 1 && Applied("new quorum", i),
            "returning voter missed the snapshot");
    }

    for (std::size_t i = 0; i < nodes_.size(); ++i) {
      Stop(i);
    }

    // A snapshot has the middle voter set. The final entry in the
    // suffix must restore the original voters when they reopen.
    for (std::size_t i = 0; i < initial.size(); ++i) {
      Open(i, {});
      const auto view = View(i);
      Check(view.snapshot.index == checkpoint && view.voters.peers == initial && view.voters.old_peers.empty() &&
                nodes_[i].restores == 2 && Applied("old quorum", i) && Applied("new quorum", i),
            "reopen did not recover the latest voters and the snapshot data");
    }

    const auto reopened = WaitForWriter();
    Check(View(reopened).status.hard_state.term > term, "reopened voters did not establish a new term");
    Submit(reopened, "returning quorum");
    Until([&] {
      for (std::size_t i = 0; i < initial.size(); ++i) {
        if (!Applied("returning quorum", i)) {
          return false;
        }
      }

      return true;
    });

    const auto follower = (reopened + 1) % initial.size();
    const auto commands = nodes_[follower].applied;
    CaptureSnapshot(follower);
    const auto second = View(follower).snapshot.index;
    Check(second > checkpoint, "the second snapshot did not advance the base");
    Stop(follower);
    Open(follower, {});

    const auto view = View(follower);
    Check(view.snapshot.index == second && view.applied == second && view.voters.peers == initial &&
              view.voters.old_peers.empty() && nodes_[follower].restores == 3 && nodes_[follower].applied == commands,
          "reopen did not recover the second snapshot");

    Submit(WaitForWriter(), "after the second snapshot");
    Until([&] { return Applied("after the second snapshot", follower); });
    auto expected = commands;
    expected.emplace_back("after the second snapshot");
    Check(nodes_[follower].applied == expected, "reopen changed the command order after the second snapshot");
  }

  void Partition() {
    const auto shape = random_() % 4;
    const auto rotation = random_() % peers_.size();
    for (std::size_t i = 0; i < peers_.size(); ++i) {
      for (std::size_t j = 0; j < peers_.size(); ++j) {
        const auto a = (i + rotation) % peers_.size();
        const auto b = (j + rotation) % peers_.size();
        switch (shape) {
          case 0:
            disconnected_[i][j] = false;
            break;
          case 1:
            disconnected_[i][j] = (a < 2) != (b < 2);
            break;
          case 2:
            disconnected_[i][j] = (a == 0) != (b == 0);
            break;
          default:
            disconnected_[i][j] = i != j && random_() % 3 == 0;
            break;
        }
      }

      std::string blocked;
      for (std::size_t j = 0; j < peers_.size(); ++j) {
        if (disconnected_[i][j]) {
          blocked += peers_[j];
        }
      }

      Trace(i, "block outgoing to " + (blocked.empty() ? "none" : blocked));
    }
  }

  void Advance(raft::TimeMs duration) {
    const auto through = now_ + duration;
    Until([&] { return now_ == through; });
  }

  std::optional<std::size_t> WritableLeader() const {
    const auto leader = Leader();
    if (leader) {
      const auto view = View(*leader);
      if (!view.changing_voters && view.voters.old_peers.empty() && !view.read_only && !view.transferring) {
        return leader;
      }
    }

    return std::nullopt;
  }

  std::size_t WaitForWriter() {
    std::optional<std::size_t> leader;
    Until([&] { return (leader = WritableLeader()).has_value(); });
    return *leader;
  }

  void WriteAfterRecovery(const std::string& name) {
    const auto deadline = now_ + 3000;
    for (uint32_t attempt = 1;; ++attempt) {
      const auto leader = WaitForWriter();
      const auto before = View(leader);
      const auto payload = name + "-" + std::to_string(attempt);
      Submit(leader, payload);

      bool applied = false;
      Until([&] {
        Check(now_ < deadline, "no write reached the voters after recovery");
        applied = std::ranges::all_of(before.voters.peers, [&](const auto& peer) {
          const auto voter = std::ranges::find(peers_, peer);
          return voter != peers_.end() && Applied(payload, static_cast<std::size_t>(voter - peers_.begin()));
        });
        const auto status = View(leader).status;
        return applied || status.role != QUORUMKIT_RAFT_LEADER ||
               status.hard_state.term != before.status.hard_state.term;
      });
      if (applied) {
        return;
      }

      Trace(leader, "write lost its leader before reaching all voters");
    }
  }

  void FaultWindow(const std::string& name, const std::vector<std::string>& initial, raft::TimeMs before_crash) {
    network_faults_ = true;
    Trace(0, "fault window " + name + " crash after " + std::to_string(before_crash));
    Advance(before_crash);
    Partition();
    if (const auto writer = WritableLeader()) {
      Submit(*writer, "during-" + std::to_string(now_));
    }

    auto victim = static_cast<std::size_t>(random_() % nodes_.size());
    if (random_() % 2 == 0) {
      victim = Leader().value_or(victim);
    }

    const auto view = View(victim);
    Trace(victim, "crash at term " + std::to_string(view.status.hard_state.term) + " log " +
                      std::to_string(view.status.last_log.index) + " commit " + std::to_string(view.committed) +
                      " configuration " + std::to_string(view.configuration_index) +
                      (view.voters.old_peers.empty() ? " stable" : " joint"));
    Stop(victim);
    Advance(80 + random_() % 260);
    Open(victim, victim < initial.size() ? initial : std::vector<std::string>{});
    Advance(1 + random_() % 80);

    disconnected_ = {};
    network_faults_ = false;
    Trace(0, "heal network");
  }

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

  void CaptureSnapshot(std::size_t i) {
    Check(nodes_[i].driver->SaveSnapshot(
              now_,
              [&](const auto& directory, std::vector<raft::SnapshotFile>& files) {
                std::ofstream out(directory / kSnapshotPayload);
                for (const auto& command : nodes_[i].applied) {
                  out << command << '\n';
                }

                out.close();
                Check(static_cast<bool>(out), "write snapshot payload");
                files.push_back({.name = kSnapshotPayload, .user_meta = {}, .source = {}, .checksum = {}});
                return std::error_code{};
              }),
          "capture snapshot");
    Trace(i, "capture snapshot at " + std::to_string(View(i).snapshot.index));
  }

  std::error_code RestoreSnapshot(std::size_t i, const std::filesystem::path& path,
                                  const raft::SnapshotManifest& manifest) {
    std::ifstream input(path / kSnapshotPayload);
    Check(static_cast<bool>(input), "open snapshot payload");
    std::vector<std::string> commands;
    for (std::string line; std::getline(input, line);) {
      commands.push_back(std::move(line));
    }

    Check(input.eof() && !input.bad(), "read snapshot payload");
    const auto index = static_cast<uint64_t>(manifest.index);
    std::vector<std::string> expected;
    for (auto it = committed_.begin(); it != committed_.end() && it->first <= index; ++it) {
      if (it->second.type == raft::EntryType::kData) {
        expected.push_back(it->second.payload);
      }
    }

    Check(commands == expected, "snapshot did not restore the committed commands");
    auto& node = nodes_[i];
    ++node.restores;
    node.applied = std::move(commands);
    node.applied_index = index;
    Trace(i, "restore snapshot at " + std::to_string(manifest.index));
    return {};
  }

  void Open(std::size_t i, std::vector<std::string> voters) {
    auto path = root_ / peers_[i];
    std::filesystem::create_directories(path / "raft_meta");
    std::filesystem::create_directories(path / "log");
    std::filesystem::create_directories(path / "snapshot");

    const raft::Driver::StartupCallbacks startup{
        .prepare = {},
        .load = [this, i](const auto& path, const auto& manifest) { return RestoreSnapshot(i, path, manifest); }};
    auto& node = nodes_[i];
    ++node.generation;
    node.applied_index = 0;
    node.configuration_index = 0;
    std::error_code ec;
    node.driver = raft::Driver::Open(
        {.data_directory = path,
         .group_id = "main",
         .local_peer = peers_[i],
         .snapshot_voters = {.peers = std::move(voters), .old_peers = {}},
         .log_options = interrupt_cut_ ? raft::SegmentLog::Options{.segment_bytes = 1} : raft::SegmentLog::Options{}},
        {.election_timeout_ms = 120,
         .election_jitter_ms = 100,
         .heartbeat_ms = 20,
         .seed = seed_,
         .max_entries_per_append = pipeline_ ? 1u : raft::DriverOptions{}.max_entries_per_append,
         .start_snapshot_reader =
             [this](const raft::PublishedSnapshot& snapshot, raft::SnapshotExport& out) {
               std::error_code ec;
               const auto id = ++reader_id_;
               auto reader = raft::SnapshotFiles::Open(snapshot.directory, {.reader_id = id}, ec);
               if (ec) {
                 return ec;
               }

               out = {.uri = "remote://" + std::string(kSnapshotAddress) + "/" + std::to_string(id),
                      .reader = std::shared_ptr<const raft::SnapshotFiles>(std::move(reader))};
               return std::error_code{};
             },
         .voter_catchup_timeout_ms = 300,
         .voter_holdoff_ms = 2 * lease_ms_,
         .leader_lease_ms = lease_ms_,
         .snapshot_address = kSnapshotAddress,
         .authorize_snapshot_source = [](auto, auto, auto address) { return address == kSnapshotAddress; },
         .max_append_flights = pipeline_ ? 3u : 1u},
        now_,
        [this, i](uint64_t index, const raft::StoredLogRecord& entry) {
          auto& node = nodes_[i];
          Check(index == node.applied_index + 1, "replica applied entries out of order");
          node.applied_index = index;

          auto [it, inserted] = committed_.try_emplace(index, entry);
          const auto& known = it->second;
          Check(inserted || (known.type == entry.type && known.term == entry.term && known.payload == entry.payload),
                "replicas applied different entries at the same position");
          if (entry.type == raft::EntryType::kData) {
            node.applied.push_back(entry.payload);
          }

          Trace(i, "apply " + std::to_string(index));
          if (auto write = node.writes.extract(index); !write.empty()) {
            const auto& proposal = write.mapped();
            if (entry.type == raft::EntryType::kData && std::cmp_equal(entry.term, proposal.term) &&
                entry.payload == proposal.payload) {
              history_.Complete(proposal.id);
              Trace(i, "client write reply " + std::to_string(proposal.id));
            }
          }

          return std::error_code{};
        },
        ec, &startup);
    Check(ec, "open replica");
    Trace(i, "open generation " + std::to_string(node.generation));
    ObserveReplicas();
  }

  void Stop(std::size_t i) {
    auto& node = nodes_[i];
    node.driver.reset();
    node.applied.clear();
    node.writes.clear();
    node.reads.clear();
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

  void ObserveReplicas() {
    for (std::size_t i = 0; i < nodes_.size(); ++i) {
      if (!nodes_[i].driver) {
        continue;
      }

      const auto view = View(i);
      if (pipeline_ && !saw_overlap_ &&
          std::ranges::any_of(view.replication, [](const auto& peer) { return peer.append_entries > 1; })) {
        saw_overlap_ = true;
        Trace(i, "overlapping appends");
      }

      auto& node = nodes_[i];
      if (node.configuration_index != view.configuration_index) {
        node.configuration_index = view.configuration_index;
        Trace(i, "configuration " + std::to_string(node.configuration_index) +
                     (view.voters.old_peers.empty() ? " stable" : " joint"));
      }

      const auto& status = view.status;
      if (status.role != QUORUMKIT_RAFT_LEADER) {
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
    quorumkit::raft::LogPosition position;
    Check(nodes_[i].driver->Submit(now_, View(i).status.hard_state.term, payload, position), "submit proposal");
    Trace(i, "submit " + std::to_string(position.index));
    Send(i);
  }

  History::Id ClientWrite(std::size_t i, History::Value value) {
    const auto id = history_.Write(value);
    const auto payload = std::to_string(value);
    Trace(i, "client write " + std::to_string(id) + " value " + payload);
    quorumkit::raft::LogPosition position;
    const auto appended = [&](quorumkit::raft::LogPosition offset) {
      nodes_[i].writes.insert_or_assign(offset.index, ClientProposal{id, offset.term, payload});
    };
    Check(nodes_[i].driver->Submit(now_, View(i).status.hard_state.term, payload, position, appended),
          "submit client write");
    Send(i);
    return id;
  }

  History::Id ClientRead(std::size_t i) {
    const auto id = history_.Read();
    Trace(i, "client read " + std::to_string(id));
    quorumkit::raft::ReadBarrier barrier;
    Check(nodes_[i].driver->AppendReadBarrier(now_, View(i).status.hard_state.term, barrier), "append read barrier");
    nodes_[i].reads.emplace(id, std::move(barrier));
    Send(i);
    return id;
  }

  History::Id QuorumRead(std::size_t i) {
    const auto id = history_.Read();
    Trace(i, "client quorum read " + std::to_string(id));

    quorumkit::raft::ReadQuorum round;
    Check(nodes_[i].driver->BeginReadQuorum(now_, View(i).status.hard_state.term, round), "start read quorum");
    nodes_[i].reads.emplace(id, std::move(round));
    Send(i);

    return id;
  }

  void LeaseRead(std::size_t i) {
    const auto id = history_.Read();
    Trace(i, "client lease read " + std::to_string(id));

    Check(nodes_[i].driver->CheckReadLease(now_, View(i).status.hard_state.term), "check read lease");
    ReplyToRead(i, id);
  }

  void ReplyToRead(std::size_t i, History::Id id) {
    const auto& applied = nodes_[i].applied;
    History::Value value = 0;
    if (!applied.empty()) {
      const auto& payload = applied.back();
      const auto end = payload.data() + payload.size();
      const auto result = std::from_chars(payload.data(), end, value);
      Check(result.ec == std::errc{} && result.ptr == end, "read invalid register value");
    }

    history_.Complete(id, value);
    Trace(i, "client read reply " + std::to_string(id) + " value " + std::to_string(value));
  }

  void PollClientReads(std::size_t i) {
    auto& node = nodes_[i];
    for (auto it = node.reads.begin(); it != node.reads.end();) {
      const auto* round = std::get_if<quorumkit::raft::ReadQuorum>(&it->second);
      const auto ec = round ? node.driver->CheckReadQuorum(*round)
                            : node.driver->CheckReadBarrier(std::get<quorumkit::raft::ReadBarrier>(it->second));

      if (ec == std::errc::resource_unavailable_try_again) {
        ++it;
        continue;
      }

      if (ec == std::errc::operation_not_permitted) {
        Trace(i, "client read lost leader " + std::to_string(it->first));
        it = node.reads.erase(it);
        continue;
      }

      Check(ec, "check pending read");
      ReplyToRead(i, it->first);
      it = node.reads.erase(it);
    }
  }

  bool Connected(std::size_t from, std::size_t to) const {
    return (isolated_ == from) == (isolated_ == to) && !disconnected_[from][to];
  }

  void SchedulePacket(std::size_t origin, const std::string& label, raft::TimeMs extra_delay,
                      const std::function<void()>& deliver, const std::function<void()>& lost) {
    auto delay = Delay() + extra_delay;
    const auto fault = network_faults_ ? random_() % 12 : 0;
    if (fault == 1) {
      Trace(origin, "drop " + label + " scheduler");
      events_.emplace(now_ + 150, lost);
      return;
    }

    if (fault == 2) {
      delay += 30 + random_() % 150;
    }

    Trace(origin, "schedule " + label + " delay " + std::to_string(delay));
    events_.emplace(now_ + delay, deliver);
    if (fault == 3) {
      const auto again = delay + Delay();
      Trace(origin, "duplicate " + label + " delay " + std::to_string(again));
      events_.emplace(now_ + again, deliver);
    }
  }

  bool InterruptCut(std::size_t follower, const raft::OutboundRequest& request) {
    if (!cut_ || follower != cut_->follower || request.token.method != raft::RpcMethod::kAppendEntries) {
      return false;
    }

    raft::AppendEntriesRequest append;
    Check(raft::DecodeAppendEntries(request.packet.body, request.packet.attachment, append), "decode append for cut");
    const auto committed = static_cast<int64_t>(cut_->committed);
    const auto old_term = static_cast<int64_t>(cut_->old_tip.term);
    if (append.term <= old_term || append.prev_log_index > committed) {
      return false;
    }

    const auto conflict = static_cast<std::size_t>(committed - append.prev_log_index);
    if (conflict >= append.entries.size() || append.entries[conflict].term <= old_term) {
      return false;
    }

    const auto applied = nodes_[follower].applied_index;
    const auto voters = View(follower).voters.peers;
    const auto log = root_ / peers_[follower] / "log";
    Check(setenv("QUORUMKIT_FAIL_DIRECTORY_SYNC", log.c_str(), 1) == 0, "arm directory sync failure");
    raft::RpcPacket reply;
    const auto ec = nodes_[follower].driver->Receive(now_, request.token.method, request.packet, reply);
    Check(unsetenv("QUORUMKIT_FAIL_DIRECTORY_SYNC") == 0, "clear directory sync failure");
    Check(ec == std::errc::io_error, "directory sync failure did not stop append");
    Check(reply.body.empty() && reply.attachment.empty(), "failed append sent a reply");
    Check(nodes_[follower].applied_index == applied, "failed append applied entries");
    Check(static_cast<bool>(nodes_[follower].driver->Receive(now_, request.token.method, request.packet, reply)),
          "failed replica accepted an append before reopen");

    Trace(follower, "interrupt cut after unlink");
    Stop(follower);
    Open(follower, voters);
    const auto recovered = View(follower).status.last_log;
    Check(recovered.index == cut_->old_tip.index - 1 && recovered.index > cut_->committed &&
              recovered.term == cut_->old_tip.term,
          "the interrupted cut did not leave the expected old prefix");
    Trace(follower, "reopen with old log through " + std::to_string(recovered.index));
    cut_.reset();
    return true;
  }

  using SendReply = std::function<void(raft::RpcPacket)>;

  void ReceiveSnapshot(std::size_t i, const raft::OutboundRequest& request, const SendReply& send_reply) {
    raft::RpcPacket reply;
    std::optional<raft::SnapshotDownloadTask> task;
    auto& node = nodes_[i];
    Check(node.driver->BeginSnapshotInstall(now_, request.packet, task, reply), "begin snapshot install");
    Send(i);
    if (!task) {
      send_reply(std::move(reply));
      return;
    }

    const auto reader = std::static_pointer_cast<const raft::SnapshotFiles>(request.token.snapshot_reader);
    Check(static_cast<bool>(reader), "missing snapshot file reader");
    const auto staged = [this, i, id = task->id, send_reply](std::shared_ptr<raft::StagedSnapshot> stage) {
      Staged(i, id, std::move(stage), send_reply);
    };
    if (schedule_ranges_) {
      range_readers_.push_back(reader);
      ScheduleRange(i, std::make_shared<Ranges>(*task, reader), staged);
      return;
    }

    const auto fetch = [&](const auto& call, auto& result) { return reader->GetFile(call, result); };
    std::error_code ec;
    auto stage = raft::StagedSnapshot::Download(task->storage, task->expected, task->reader.reader_id, {}, fetch, ec);
    Check(ec, "stage snapshot files");
    staged(std::move(stage));
  }

  using StageReady = std::function<void(std::shared_ptr<raft::StagedSnapshot>)>;

  void ScheduleRange(std::size_t peer, std::shared_ptr<Ranges> job, StageReady staged) {
    // Charge two virtual milliseconds per step. A lost range adds ten
    // milliseconds. Other voters keep their original timers and delays.
    const auto due = now_ + (job->Missing() ? 12 : 2);
    events_.emplace(due, [this, peer, generation = nodes_[peer].generation, job = std::move(job),
                          staged = std::move(staged)]() mutable {
      if (!nodes_[peer].driver || nodes_[peer].generation != generation) {
        return;
      }

      Trace(peer, job->Event());
      const auto error = job->Step();
      if (job->Missing()) {
        Check(error == std::errc::resource_unavailable_try_again, "lost range advanced the cursor");
        Trace(peer, "lose reply at offset 8");
      } else {
        Check(error, "copy snapshot range");
      }

      if (auto stage = job->Take()) {
        staged(std::move(stage));
      } else {
        ScheduleRange(peer, std::move(job), std::move(staged));
      }
    });
  }

  void Staged(std::size_t i, uint64_t id, std::shared_ptr<raft::StagedSnapshot> stage, const SendReply& send_reply) {
    Check(static_cast<bool>(stage), "missing staged snapshot");
    Trace(i, "stage snapshot at " + std::to_string(stage->Manifest().index));
    const bool hold = completion_.Matches(i);
    auto finish = [this, i, generation = nodes_[i].generation, id, stage = std::move(stage), send_reply, hold] {
      auto& node = nodes_[i];
      if (!node.driver || node.generation != generation) {
        return;
      }

      const auto load = [this, i](const auto& path, const auto& manifest) {
        return RestoreSnapshot(i, path, manifest);
      };
      raft::RpcPacket reply;
      Check(node.driver->CompleteSnapshotInstall(now_, id, stage.get(), load, reply), "complete snapshot install");
      raft::InstallSnapshotResponse result;
      Check(raft::DecodeInstallResponse(reply, result), "decode snapshot reply");
      const auto expected = hold ? raft::SnapshotPublication::kUnchanged : raft::SnapshotPublication::kPublished;
      Check(result.success == !hold && stage->Publication() == expected, "snapshot completion ignored its term or ID");
      Check(static_cast<uint64_t>(result.term) == View(i).status.hard_state.term, "snapshot reply used the old term");
      Trace(i, result.success ? "accept completed snapshot" : "reject old snapshot completion");
      Send(i);
      if (result.success && install_reply_.Matches(i)) {
        Trace(i, "hold install reply at " + std::to_string(View(i).snapshot.index));
        install_reply_.Capture(i, [send_reply, reply = std::move(reply)]() mutable { send_reply(std::move(reply)); });
        return;
      }
      send_reply(std::move(reply));
    };
    if (hold) {
      completion_.Capture(i, std::move(finish));
      return;
    }

    // The next offer has already claimed this learner. A delayed
    // completion must check the old ticket against the new one.
    if (completion_.ready()) {
      completion_.Release();
    }

    events_.emplace(now_ + Delay(), std::move(finish));
  }

  void Send(std::size_t i) {
    ObserveReplicas();
    PollClientReads(i);
    for (auto& request : nodes_[i].driver->TakeRequests()) {
      const auto target = std::ranges::find(peers_, request.token.peer);
      Check(target != peers_.end(), "unknown destination");
      const auto j = static_cast<std::size_t>(target - peers_.begin());
      const auto generation = nodes_[j].generation;
      const auto id = std::to_string(++rpc_id_);
      Trace(i, "send " + id + " method " + std::to_string(static_cast<int>(request.token.method)) + " term " +
                   std::to_string(request.token.term) + " to " + peers_[j]);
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

      const auto lost = [complete] { complete(std::optional<raft::RpcPacket>{}); };
      const auto deliver = [this, i, j, id, generation, request = std::move(request), complete, lost] {
        auto& target = nodes_[j];
        if (!target.driver || target.generation != generation || !Connected(i, j)) {
          Trace(j, "drop request " + id + (Connected(i, j) ? " target stopped or reopened" : " partition"));
          events_.emplace(now_ + 25, lost);
          return;
        }

        Trace(j, "deliver request " + id);
        if (InterruptCut(j, request)) {
          events_.emplace(now_ + 25, lost);
          return;
        }

        const auto send_reply = [this, i, j, id, complete, lost](raft::RpcPacket reply) {
          const bool slow =
              slow_replies_ && slow_replies_->first == j && View(j).status.last_log.index >= slow_replies_->second;
          SchedulePacket(
              j, "reply " + id, slow ? 500 : 0,
              [this, i, j, id, complete, lost, reply = std::move(reply)] {
                if (!Connected(j, i)) {
                  Trace(i, "drop reply " + id + " partition");
                  lost();
                } else {
                  complete(std::optional{reply});
                }
              },
              lost);
        };
        if (request.token.method == raft::RpcMethod::kInstallSnapshot) {
          ReceiveSnapshot(j, request, send_reply);
        } else {
          raft::RpcPacket reply;
          Check(target.driver->Receive(now_, request.token.method, request.packet, reply), "deliver RPC");
          Send(j);
          send_reply(std::move(reply));
        }
      };
      SchedulePacket(i, "request " + id, 0, deliver, lost);
    }
  }

  static constexpr raft::TimeMs kMaxPacketDelay = 7;

  raft::TimeMs Delay() { return 1 + random_() % kMaxPacketDelay; }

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

  const std::vector<std::string> peers_;
  std::vector<Node> nodes_;
  std::map<uint64_t, raft::StoredLogRecord> committed_;
  std::map<uint64_t, std::size_t> leaders_;
  std::multimap<raft::TimeMs, std::function<void()>> events_;
  std::optional<std::size_t> isolated_;
  std::array<std::array<bool, 6>, 6> disconnected_{};
  bool network_faults_ = false;
  std::optional<std::pair<std::size_t, uint64_t>> slow_replies_;
  std::vector<std::string>& trace_;
  History history_;
  uint32_t lease_ms_ = 0;
  std::minstd_rand random_;
  uint32_t seed_;
  bool interrupt_cut_;
  bool pipeline_;
  bool saw_overlap_ = false;
  std::optional<SegmentCut> cut_;
  raft::TimeMs now_ = 0;
  uint64_t rpc_id_ = 0;
  int64_t reader_id_ = 0;
  Hold completion_;
  Hold install_reply_;
  bool schedule_ranges_ = false;
  std::vector<std::weak_ptr<const raft::SnapshotFiles>> range_readers_;
  std::filesystem::path root_;
};

}  // namespace simulation

#endif
