#include <iostream>

#include "simulation.hpp"

namespace simulation {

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

void Cluster::Run() {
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
  Check(nodes_[*first].driver->ChangeVoters(now_, epoch.status.hard_state.term, initial) ==
            std::errc::operation_in_progress,
        "expected a busy leader during learner catch-up");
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

void Cluster::RunDisjointVoterHandoff() {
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
    Check(View(i).status.role != QUORUMKIT_RAFT_LEADER, "a removed voter stayed leader");
    Check(!Applied("new quorum", i), "a removed voter applied a command across the partition");
  }

  for (std::size_t i = initial.size(); i < nodes_.size(); ++i) {
    Check(Applied("old quorum", i), "the new voters lost a committed command");
  }

  ReturnToOldVoters(WaitForWriter(), initial);
}

void Cluster::RunCompetingVoterChanges() {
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
  Check(nodes_[original].driver->ChangeVoters(now_, before.status.hard_state.term, initial) ==
            std::errc::operation_in_progress,
        "expected a busy leader after the joint write");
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
  Check(repaired.configuration_index == final && repaired.voters.peers == target && repaired.voters.old_peers.empty() &&
            Applied("1", original),
        "suffix repair did not restore the committed configuration and data");

  const auto read = ClientRead(successor);
  Until([&] { return history_.Completed(read); });
  Check(history_.Linearizable(), "client register history is not linearizable across competing changes");
}

void Cluster::RunClientHistory() {
  // All voters use the same virtual clock and wait twice the lease before voting.
  lease_ms_ = 40;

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

  const auto concurrent_read = QuorumRead(leader);
  const auto concurrent_write = ClientWrite(leader, 2);
  if (pipeline_) {
    Check(saw_overlap_, "appends did not overlap during client calls");
  }

  Until([&] { return history_.Completed(concurrent_write) && history_.Completed(concurrent_read); });

  isolated_ = leader;
  Trace(leader, "isolate client leader");
  const auto unknown_write = ClientWrite(leader, 3);
  const auto interrupted_read = ClientRead(leader);
  const auto isolated_round = QuorumRead(leader);

  // A lease can cover a read just after isolation. It expires before a new election.
  LeaseRead(leader);
  Advance(lease_ms_ + random_() % 15);
  const auto term = View(leader).status.hard_state.term;
  Check(nodes_[leader].driver->CheckReadLease(now_, term) == std::errc::resource_unavailable_try_again,
        "isolated leader renewed its lease");
  Check(!history_.Completed(unknown_write) && !history_.Completed(interrupted_read) &&
            !history_.Completed(isolated_round),
        "isolated leader completed a call that needs a quorum");

  Stop(leader);

  const auto successor = WaitForWriter();
  Check(successor != leader, "the stopped replica served another client");
  const auto later_write = ClientWrite(successor, 4);
  const auto later_read = QuorumRead(successor);
  const auto final_write = ClientWrite(successor, 5);
  Until([&] {
    return history_.Completed(later_write) && history_.Completed(later_read) && history_.Completed(final_write);
  });

  LeaseRead(successor);

  isolated_.reset();
  Open(leader, voters);
  const auto final_read = ClientRead(successor);
  Until([&] { return history_.Completed(final_read) && Applied("5", leader); });
  Check(!Applied("3", leader), "the isolated write survived the conflicting suffix repair");
  Check(history_.Linearizable(), "client register history is not linearizable");
}

void Cluster::RunSnapshotCatchUp(CatchUp mode) {
  schedule_ranges_ = mode == CatchUp::kRanges;
  const bool restart_before_reply = mode != CatchUp::kInline;
  const std::vector<std::string> initial{peers_[0], peers_[1], peers_[2]};
  for (std::size_t i = 0; i < initial.size(); ++i) {
    Open(i, initial);
  }

  const auto leader = WaitForWriter();
  const auto term = View(leader).status.hard_state.term;
  const auto follower = (leader + 1) % initial.size();
  const auto other = (leader + 2) % initial.size();

  // Wait for both replies to the opening no-op before dropping packets.
  Until([&] {
    const auto view = View(leader);
    return std::ranges::all_of(view.replication, [&](const auto& peer) { return peer.next_index > view.committed; });
  });

  // Let the other two replicas commit the entry first.
  isolated_ = follower;
  Submit(leader, "before snapshot");
  Until([&] { return Applied("before snapshot", leader); });

  // Drop replies until the acknowledgment for the compacted entry is lost.
  disconnected_[follower][leader] = true;
  isolated_.reset();
  Until([&] { return Applied("before snapshot", follower); });
  CaptureSnapshot(follower);
  Advance(kMaxPacketDelay);
  disconnected_[follower][leader] = false;

  // Only the follower with the snapshot can help commit the next write.
  isolated_ = other;
  Submit(leader, "after follower compaction");
  Until([&] { return Applied("after follower compaction", follower); });
  Check(View(leader).status.hard_state.term == term, "compaction forced an election");

  isolated_.reset();
  Until([&] { return Applied("after follower compaction", other); });
  CaptureSnapshot(leader);

  constexpr std::size_t learner = 3;
  Open(learner, {});
  auto target = initial;
  target[leader] = peers_[learner];
  std::ranges::sort(target);
  completion_.Arm(learner);
  Check(nodes_[leader].driver->ChangeVoters(now_, View(leader).status.hard_state.term, target),
        "start snapshot catch-up");
  Send(leader);
  Until([&] { return completion_.ready(); });
  Check(View(learner).snapshot.index == 0 && nodes_[learner].restores == 0, "the learner installed the held snapshot");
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
  if (restart_before_reply) {
    install_reply_.Arm(learner);
  }
  Check(nodes_[successor].driver->ChangeVoters(now_, View(successor).status.hard_state.term, target),
        "retry snapshot catch-up");
  Send(successor);

  if (restart_before_reply) {
    Until([&] { return install_reply_.ready(); });
    Check(nodes_[learner].restores == 1 && View(learner).snapshot.index == newer, "reply before activation");
    Check(View(successor).changing_voters, "promotion finished before the install reply");

    // The learner has published this cut. Its reply belongs to the
    // sender's original call and survives a restart of the learner.
    Stop(learner);
    Open(learner, {});
    Check(nodes_[learner].restores == 2 && View(learner).snapshot.index == newer, "lost cut on restart");
    Trace(learner, "release install reply at " + std::to_string(newer));
    install_reply_.Release();
  }

  Until([&] {
    const auto view = View(successor);
    return view.voters.peers == target && !view.changing_voters;
  });
  const unsigned restores = restart_before_reply ? 2 : 1;
  Check(!completion_.pending() && !install_reply_.pending(), "snapshot event still held");
  if (schedule_ranges_) {
    Check(range_readers_.size() == 2 &&
              std::ranges::all_of(range_readers_, [](const auto& pin) { return pin.expired(); }),
          "a completed download still pins its reader");
    const auto storage = root_ / peers_[learner] / "snapshot";
    std::optional<raft::PublishedSnapshot> active;
    Check(raft::LoadLatestSnapshot(storage, active), "inspect the learner snapshot");
    Check(active && std::cmp_equal(active->manifest.index, newer) &&
              std::ranges::distance(std::filesystem::directory_iterator(storage)) == 1,
          "expected only the newer published image");
  }
  Check(View(learner).snapshot.index == newer && nodes_[learner].restores == restores &&
            Applied("before snapshot", learner) && Applied("during snapshot catch-up", learner),
        "the learner did not restore the newer snapshot exactly once");

  Stop(learner);
  Open(learner, {});
  Check(View(learner).snapshot.index == newer && nodes_[learner].restores == restores + 1 &&
            Applied("before snapshot", learner) && Applied("during snapshot catch-up", learner),
        "reopen did not restore the installed snapshot");
  Submit(successor, "after snapshot");
  Until([&] { return Applied("after snapshot", learner); });
}

void Cluster::RunFaults() {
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

}  // namespace simulation

int main(int argc, char** argv) {
  uint32_t seed = 1;
  bool print_trace = false;
  bool pipeline = false;
  constexpr std::array<std::string_view, 8> modes{"--faults", "--cut",     "--snapshot", "--held-reply",
                                                  "--ranges", "--clients", "--disjoint", "--competing"};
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
                   " [--faults | --cut | --snapshot | --held-reply | --ranges | --clients | --disjoint | --competing]"
                   " [--pipeline] [--trace]\n";
      return 2;
    }

    have_seed = true;
  }

  const auto replay =
      std::to_string(seed) + (mode.empty() ? "" : " " + std::string(mode)) + (pipeline ? " --pipeline" : "");
  std::vector<std::string> trace;
  int run = 1;
  const auto simulate = [&] {
    simulation::Cluster cluster(seed, trace, mode == "--cut", pipeline, mode == "--disjoint");
    if (mode == "--faults") {
      cluster.RunFaults();
    } else if (mode == "--snapshot") {
      cluster.RunSnapshotCatchUp(simulation::Cluster::CatchUp::kInline);
    } else if (mode == "--held-reply") {
      cluster.RunSnapshotCatchUp(simulation::Cluster::CatchUp::kHeldReply);
    } else if (mode == "--ranges") {
      cluster.RunSnapshotCatchUp(simulation::Cluster::CatchUp::kRanges);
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
      simulation::CheckHistorySearch();
    }

    simulate();
    const auto first = std::exchange(trace, {});
    ++run;
    simulate();
    simulation::Check(first == trace, "same seed produced different traces");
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
