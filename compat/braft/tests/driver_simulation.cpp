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

#include "quorumkit/braft/append_entries.hpp"
#include "quorumkit/braft/driver.hpp"
#include "quorumkit/braft/snapshot_files.hpp"
#include "register_history.hpp"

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

using History = raft::test::RegisterHistory;

void CheckHistorySearch() {
  History stale;
  stale.Complete(stale.Write(1));
  stale.Complete(stale.Read(), 0);
  Check(!stale.Linearizable(), "history search accepted a stale read after a write response");

  History concurrent;
  const auto read = concurrent.Read();
  concurrent.Complete(concurrent.Write(1));
  concurrent.Complete(read, 0);
  Check(concurrent.Linearizable(), "history search rejected an overlapping read");

  History unknown;
  unknown.Write(1);
  unknown.Complete(unknown.Read(), 1);
  Check(unknown.Linearizable(), "history search lost a write with no response");
  unknown.Complete(unknown.Read(), 2);
  Check(!unknown.Linearizable(), "history search accepted an unwritten value");
}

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
    held_snapshot_ = {};
    events_.clear();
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
    if (interrupt_cut_) {
      Submit(*first, "uncommitted tail");
      cut_ = SegmentCut{*first, View(*first).status.last_log, epoch.committed};
    }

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
    Check(!cut_, "the conflicting append did not interrupt the cut");
    Check(Applied("before", *first) && !Applied("uncommitted", *first) && !Applied("uncommitted tail", *first),
          "restart did not repair the suffix");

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

  void RunDisjointVoterHandoff() {
    const auto split = peers_.begin() + 3;
    const std::vector<std::string> initial(peers_.begin(), split);
    const std::vector<std::string> target(split, peers_.end());
    for (std::size_t i = 0; i < initial.size(); ++i) {
      Open(i, initial);
    }

    const auto original = WaitForWriter();
    Submit(original, "old quorum");
    Until([&] { return Applied("old quorum", 0) && Applied("old quorum", 1) && Applied("old quorum", 2); });
    for (std::size_t i = initial.size(); i < nodes_.size(); ++i) {
      Open(i, {});
    }

    const auto before = View(original);
    Check(nodes_[original].driver->ChangeVoters(now_, before.status.hard_state.term, target), "replace all voters");
    Send(original);
    const auto joint_index = before.status.last_log.index + 1;
    Until([&] {
      const auto view = View(original);
      return view.committed == joint_index && view.configuration_index == joint_index + 1;
    });

    Trace(original, "crash before the final configuration reaches the new voters");
    Stop(original);
    Until([&] {
      for (std::size_t i = initial.size(); i < nodes_.size(); ++i) {
        const auto view = View(i);
        if (view.voters.peers != target || !view.voters.old_peers.empty() || view.applied < view.configuration_index) {
          return false;
        }
      }

      return true;
    });

    // The old side can no longer form a quorum, even if every old voter
    // returns and a removed node has not seen the final configuration.
    const auto prior_leaders = leaders_;
    for (std::size_t i = 0; i < nodes_.size(); ++i) {
      for (std::size_t j = 0; j < nodes_.size(); ++j) {
        disconnected_[i][j] = (i < initial.size()) != (j < initial.size());
      }
    }

    Trace(original, "separate the old and new stable voters");
    Open(original, initial);
    const auto recovered = View(original);
    Check(recovered.voters.peers == target && recovered.voters.old_peers.empty() &&
              recovered.configuration_index == joint_index + 1,
          "the old leader did not recover the final configuration");

    const auto successor = WaitForWriter();
    Check(successor >= initial.size() && View(successor).status.hard_state.term > before.status.hard_state.term,
          "the new voters did not elect a leader");
    Submit(successor, "new quorum");
    Until([&] {
      for (std::size_t i = initial.size(); i < nodes_.size(); ++i) {
        if (!Applied("new quorum", i)) {
          return false;
        }
      }

      return true;
    });

    Advance(600);
    for (const auto& [term, leader] : leaders_) {
      Check(leader >= initial.size() || prior_leaders.contains(term), "the removed voters elected a leader");
    }

    for (std::size_t i = 0; i < initial.size(); ++i) {
      Check(View(i).status.role != QUORUMKIT_LEADER, "a removed voter stayed leader");
      Check(!Applied("new quorum", i), "a removed voter applied a command across the partition");
    }

    for (std::size_t i = initial.size(); i < nodes_.size(); ++i) {
      Check(Applied("old quorum", i), "the new voters lost a committed command");
    }

    ReturnToOldVoters(WaitForWriter(), initial);
  }

  void RunCompetingVoterChanges() {
    const std::vector<std::string> initial{peers_[0], peers_[1], peers_[2]};
    for (std::size_t i = 0; i < initial.size(); ++i) {
      Open(i, initial);
    }

    const auto original = WaitForWriter();
    const auto first_write = ClientWrite(original, 1);
    Until([&] { return Applied("1", 0) && Applied("1", 1) && Applied("1", 2); });
    Check(history_.Completed(first_write), "the initial write did not finish");

    // This target needs no learner, so the leader can write a joint entry
    // locally before sending anything to the other old voters.
    isolated_ = original;
    Trace(original, "isolate before joint append");
    const auto before = View(original);
    auto abandoned = initial;
    abandoned.erase(abandoned.begin() + (original + 1) % initial.size());
    Check(nodes_[original].driver->ChangeVoters(now_, before.status.hard_state.term, abandoned),
          "append an isolated voter change");
    const auto abandoned_index = before.committed + 1;
    const auto joint = View(original);
    Check(joint.configuration_index == abandoned_index && joint.committed == before.committed &&
              joint.voters.peers == abandoned && joint.voters.old_peers == initial,
          "the isolated leader did not write an uncommitted joint entry");
    Stop(original);

    const auto successor = WaitForWriter();
    const auto elected = View(successor);
    Check(successor != original && elected.status.hard_state.term > before.status.hard_state.term &&
              elected.voters.peers == initial && elected.voters.old_peers.empty(),
          "the old majority did not elect a successor");
    Check(committed_.at(abandoned_index).type == raft::EntryType::kNoOp,
          "the successor did not replace the abandoned position with its barrier");

    Open(original, initial);
    const auto recovered = View(original);
    Check(recovered.configuration_index == abandoned_index && recovered.voters.peers == abandoned &&
              recovered.voters.old_peers == initial,
          "reopen lost the isolated joint entry");

    constexpr std::size_t learner = 3;
    Open(learner, {});
    std::vector<std::string> target{peers_[original], peers_[successor], peers_[learner]};
    std::ranges::sort(target);
    Check(nodes_[successor].driver->ChangeVoters(now_, elected.status.hard_state.term, target),
          "append a different voter change");
    Send(successor);
    Until([&] {
      const auto view = View(successor);
      return view.voters.peers == target && !view.changing_voters && view.applied >= view.configuration_index;
    });
    Check(View(original).configuration_index == abandoned_index, "the isolated replica left its partition");

    const auto final = View(successor).configuration_index;
    const auto next_write = ClientWrite(successor, 2);
    Until([&] { return history_.Completed(next_write) && Applied("2", learner); });

    isolated_.reset();
    Trace(original, "heal and replace the abandoned joint entry");
    Until([&] { return Applied("2", original); });
    const auto repaired = View(original);
    Check(repaired.configuration_index == final && repaired.voters.peers == target &&
              repaired.voters.old_peers.empty() && Applied("1", original),
          "suffix repair did not restore the committed configuration and data");

    const auto read = ClientRead(successor);
    Until([&] { return history_.Completed(read); });
    Check(history_.Linearizable(), "client register history is not linearizable across competing changes");
  }

  void RunClientHistory() {
    const std::vector<std::string> voters{peers_[0], peers_[1], peers_[2]};
    for (std::size_t i = 0; i < voters.size(); ++i) {
      Open(i, voters);
    }

    const auto leader = WaitForWriter();
    const auto initial_write = ClientWrite(leader, 1);
    const auto initial_read = ClientRead(leader);
    Check(!history_.Completed(initial_write) && !history_.Completed(initial_read),
          "client got a response before replication");
    Until([&] { return history_.Completed(initial_write) && history_.Completed(initial_read); });

    const auto concurrent_read = ClientRead(leader);
    const auto concurrent_write = ClientWrite(leader, 2);
    if (pipeline_) {
      Check(saw_overlap_, "appends did not overlap during client calls");
    }

    Until([&] { return history_.Completed(concurrent_write) && history_.Completed(concurrent_read); });

    isolated_ = leader;
    Trace(leader, "isolate client leader");
    const auto unknown_write = ClientWrite(leader, 3);
    const auto interrupted_read = ClientRead(leader);
    Advance(1 + random_() % 35);
    Check(!history_.Completed(unknown_write) && !history_.Completed(interrupted_read),
          "minority replica answered a client");
    Stop(leader);

    const auto successor = WaitForWriter();
    Check(successor != leader, "the stopped replica served another client");
    const auto later_write = ClientWrite(successor, 4);
    const auto later_read = ClientRead(successor);
    const auto final_write = ClientWrite(successor, 5);
    Until([&] {
      return history_.Completed(later_write) && history_.Completed(later_read) && history_.Completed(final_write);
    });

    isolated_.reset();
    Open(leader, voters);
    const auto final_read = ClientRead(successor);
    Until([&] { return history_.Completed(final_read) && Applied("5", leader); });
    Check(!Applied("3", leader), "the isolated write survived the conflicting suffix repair");
    Check(history_.Linearizable(), "client register history is not linearizable");
  }

  void RunSnapshotCatchUp() {
    const std::vector<std::string> initial{peers_[0], peers_[1], peers_[2]};
    for (std::size_t i = 0; i < initial.size(); ++i) {
      Open(i, initial);
    }

    const auto leader = WaitForWriter();
    Submit(leader, "before snapshot");
    Until([&] {
      return Applied("before snapshot", 0) && Applied("before snapshot", 1) && Applied("before snapshot", 2);
    });
    CaptureSnapshot(leader);

    constexpr std::size_t learner = 3;
    Open(learner, {});
    auto target = initial;
    target[leader] = peers_[learner];
    std::ranges::sort(target);
    hold_next_snapshot_ = true;
    Check(nodes_[leader].driver->ChangeVoters(now_, View(leader).status.hard_state.term, target),
          "start snapshot catch-up");
    Send(leader);
    Until([&] { return static_cast<bool>(held_snapshot_); });
    Check(View(learner).snapshot.index == 0 && nodes_[learner].restores == 0,
          "the learner installed the held snapshot");
    const auto old_term = View(leader).status.hard_state.term;
    const auto old_index = View(leader).snapshot.index;
    Stop(leader);

    const auto successor = WaitForWriter();
    Check(successor != leader && View(successor).status.hard_state.term > old_term, "no successor for snapshot retry");
    Submit(successor, "during snapshot catch-up");
    Until([&] { return Applied("during snapshot catch-up", successor); });
    CaptureSnapshot(successor);
    const auto newer = View(successor).snapshot.index;
    Check(newer > old_index, "the retry did not use a newer snapshot");
    Check(nodes_[successor].driver->ChangeVoters(now_, View(successor).status.hard_state.term, target),
          "retry snapshot catch-up");
    Send(successor);
    Until([&] {
      const auto view = View(successor);
      return view.voters.peers == target && !view.changing_voters;
    });
    Check(!held_snapshot_ && View(learner).snapshot.index == newer && nodes_[learner].restores == 1 &&
              Applied("before snapshot", learner) && Applied("during snapshot catch-up", learner),
          "the learner did not restore the newer snapshot exactly once");

    Stop(learner);
    Open(learner, {});
    Check(View(learner).snapshot.index == newer && nodes_[learner].restores == 2 &&
              Applied("before snapshot", learner) && Applied("during snapshot catch-up", learner),
          "reopen did not restore the installed snapshot");
    Submit(successor, "after snapshot");
    Until([&] { return Applied("after snapshot", learner); });
  }

  void RunFaults() {
    const std::vector<std::string> initial{peers_[0], peers_[1], peers_[2]};
    for (std::size_t i = 0; i < nodes_.size(); ++i) {
      Open(i, i < initial.size() ? initial : std::vector<std::string>{});
    }

    FaultWindow("election", initial, 1 + random_() % 260);
    WriteAfterRecovery("before-change");
    const auto leader = WaitForWriter();
    auto target = initial;
    if (random_() % 2 == 0) {
      const auto removed = (leader + 1 + random_() % (initial.size() - 1)) % initial.size();
      target[removed] = peers_.back();
    } else {
      target.push_back(peers_.back());
    }

    std::ranges::sort(target);
    Trace(leader, "begin voter change");
    network_faults_ = true;
    Check(nodes_[leader].driver->ChangeVoters(now_, View(leader).status.hard_state.term, target), "start voter change");
    Send(leader);
    FaultWindow("voter change", initial, 1 + random_() % 180);
    FaultWindow("replication", initial, 1 + random_() % 200);
    FaultWindow("replication", initial, 1 + random_() % 200);

    WriteAfterRecovery("after-faults");
  }

 private:
  static constexpr auto kSnapshotAddress = "127.0.0.1:5000";
  static constexpr auto kSnapshotPayload = "commands";

  struct SegmentCut {
    std::size_t follower;
    quorumkit::LogPosition old_tip;
    uint64_t committed;
  };

  struct ClientProposal {
    History::Id id;
    uint64_t term;
    std::string payload;
  };

  struct Node {
    uint64_t generation = 0;
    uint64_t applied_index = 0;
    uint64_t configuration_index = 0;
    unsigned restores = 0;
    std::unique_ptr<raft::Driver> driver;
    std::vector<std::string> applied;
    std::map<uint64_t, ClientProposal> writes;
    std::map<History::Id, quorumkit::ReadBarrier> reads;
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
        return applied || status.role != QUORUMKIT_LEADER || status.hard_state.term != before.status.hard_state.term;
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

  History::Id ClientWrite(std::size_t i, History::Value value) {
    const auto id = history_.Write(value);
    const auto payload = std::to_string(value);
    Trace(i, "client write " + std::to_string(id) + " value " + payload);
    quorumkit::LogPosition position;
    const auto appended = [&](quorumkit::LogPosition offset) {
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
    quorumkit::ReadBarrier barrier;
    Check(nodes_[i].driver->AppendReadBarrier(now_, View(i).status.hard_state.term, barrier), "append read barrier");
    nodes_[i].reads.emplace(id, std::move(barrier));
    Send(i);
    return id;
  }

  void PollClientReads(std::size_t i) {
    auto& node = nodes_[i];
    for (auto it = node.reads.begin(); it != node.reads.end();) {
      const auto ec = node.driver->CheckReadBarrier(it->second);
      if (ec == std::errc::resource_unavailable_try_again) {
        ++it;
        continue;
      }

      if (ec == std::errc::operation_not_permitted) {
        Trace(i, "client read lost leader " + std::to_string(it->first));
        it = node.reads.erase(it);
        continue;
      }

      Check(ec, "check read barrier");
      History::Value value = 0;
      if (!node.applied.empty()) {
        const auto& payload = node.applied.back();
        const auto end = payload.data() + payload.size();
        const auto result = std::from_chars(payload.data(), end, value);
        Check(result.ec == std::errc{} && result.ptr == end, "read invalid register value");
      }

      history_.Complete(it->first, value);
      Trace(i, "client read reply " + std::to_string(it->first) + " value " + std::to_string(value));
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
    const auto fetch = [&](const auto& call, auto& result) { return reader->GetFile(call, result); };
    std::error_code ec;
    std::shared_ptr<raft::StagedSnapshot> stage =
        raft::StagedSnapshot::Download(task->storage, task->expected, task->reader.reader_id, {}, fetch, ec);
    Check(ec, "stage snapshot files");
    Check(static_cast<bool>(stage), "missing staged snapshot");
    Trace(i, "stage snapshot at " + std::to_string(task->expected.index));
    const bool hold = std::exchange(hold_next_snapshot_, false);
    auto finish = [this, i, generation = node.generation, id = task->id, stage = std::move(stage), send_reply, hold] {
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
      Check(result.success == !hold && stage->Published() == !hold, "snapshot completion ignored its term or ID");
      Check(static_cast<uint64_t>(result.term) == View(i).status.hard_state.term, "snapshot reply used the old term");
      Trace(i, result.success ? "accept completed snapshot" : "reject old snapshot completion");
      Send(i);
      send_reply(std::move(reply));
    };
    if (hold) {
      held_snapshot_ = std::move(finish);
      return;
    }

    if (held_snapshot_) {
      auto old = std::exchange(held_snapshot_, {});
      old();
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
  std::minstd_rand random_;
  uint32_t seed_;
  bool interrupt_cut_;
  bool pipeline_;
  bool saw_overlap_ = false;
  std::optional<SegmentCut> cut_;
  raft::TimeMs now_ = 0;
  uint64_t rpc_id_ = 0;
  int64_t reader_id_ = 0;
  bool hold_next_snapshot_ = false;
  std::function<void()> held_snapshot_;
  std::filesystem::path root_;
};

}  // namespace

int main(int argc, char** argv) {
  uint32_t seed = 1;
  bool print_trace = false;
  bool pipeline = false;
  constexpr std::array<std::string_view, 6> modes{"--faults",  "--cut",      "--snapshot",
                                                  "--clients", "--disjoint", "--competing"};
  std::string_view mode;
  bool have_seed = false;
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg(argv[i]);
    if (arg == "--trace" && !print_trace) {
      print_trace = true;
      continue;
    }

    if (arg == "--pipeline" && !pipeline) {
      pipeline = true;
      continue;
    }

    if (mode.empty() && std::ranges::find(modes, arg) != modes.end()) {
      mode = arg;
      continue;
    }

    const auto result = std::from_chars(arg.data(), arg.data() + arg.size(), seed);
    if (have_seed || result.ec != std::errc{} || result.ptr != arg.data() + arg.size()) {
      std::cerr << "Usage: quorumkit_driver_simulation [seed]"
                   " [--faults | --cut | --snapshot | --clients | --disjoint | --competing] [--pipeline] [--trace]\n";
      return 2;
    }

    have_seed = true;
  }

  const auto replay =
      std::to_string(seed) + (mode.empty() ? "" : " " + std::string(mode)) + (pipeline ? " --pipeline" : "");
  std::vector<std::string> trace;
  int run = 1;
  const auto simulate = [&] {
    Cluster cluster(seed, trace, mode == "--cut", pipeline, mode == "--disjoint");
    if (mode == "--faults") {
      cluster.RunFaults();
    } else if (mode == "--snapshot") {
      cluster.RunSnapshotCatchUp();
    } else if (mode == "--clients") {
      cluster.RunClientHistory();
    } else if (mode == "--disjoint") {
      cluster.RunDisjointVoterHandoff();
    } else if (mode == "--competing") {
      cluster.RunCompetingVoterChanges();
    } else {
      cluster.Run();
    }
  };
  try {
    if (mode == "--clients") {
      CheckHistorySearch();
    }

    simulate();
    const auto first = std::exchange(trace, {});
    ++run;
    simulate();
    Check(first == trace, "same seed produced different traces");
    std::cout << "Seed " << replay << ": " << trace.size() << " trace events\n";
    if (print_trace) {
      for (const auto& entry : trace) {
        std::cout << entry << '\n';
      }
    }
  } catch (const std::exception& error) {
    std::cerr << "Seed " << replay << " run " << run << ": " << error.what() << '\n';
    constexpr std::size_t kRecentEvents = 80;
    const auto start = print_trace || trace.size() <= kRecentEvents ? 0 : trace.size() - kRecentEvents;
    std::cerr << "Events " << start << ".." << trace.size() << '\n';
    for (std::size_t i = start; i < trace.size(); ++i) {
      std::cerr << trace[i] << '\n';
    }

    return 1;
  }
}
