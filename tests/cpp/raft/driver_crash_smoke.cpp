#include <cstdlib>
#include <iostream>

#include "memory_storage.hpp"
#include "quorumkit/raft/driver.hpp"

namespace quorumkit::raft::test {
namespace {

void Check(bool ok, std::string_view message) {
  if (!ok) {
    std::cerr << "Crash test failed: " << message << '\n';
    std::exit(EXIT_FAILURE);
  }
}

std::unique_ptr<Driver> Open(Disk& disk, const ReplicaConfig& config, const Driver::Apply& apply, TimeMs now) {
  std::error_code ec;
  auto driver = Driver::Open(config, {}, std::make_unique<MemoryStorage>(disk), {}, now, apply, ec);
  Check(driver && !ec, "could not open the replica");
  return driver;
}

void CheckStopped(Driver& driver, TimeMs now) {
  Check(driver.Tick(now) == std::errc::io_error, "the driver must stay stopped after a write error");
  Check(driver.TakeRequests().empty(), "a stopped driver sent a request");
}

void RecoverAfterVoteWriteFailure(bool vote_survives) {
  Disk disk;
  const ReplicaConfig config{.group_id = "g", .local_peer = "b", .initial_voters = {{"a", "b", "c"}, {}}};
  const auto apply = [](uint64_t, const LogEntry&) { return std::error_code{}; };

  // A asks B for its vote. Fail before the write or during sync.
  auto driver = Open(disk, config, apply, 0);
  disk.fail_vote = !vote_survives;
  disk.fail_vote_sync = vote_survives;

  const protocol::VoteRequest vote_a{.route = {.group = "g", .from = "a", .to = "b"}, .term = 1, .last_log = {}};
  protocol::VoteResponse reply{.term = 99, .granted = false, .previous_term = {}};
  const auto error = driver->ReceiveVote(1, vote_a, false, reply);

  // Term 99 marks the caller's untouched reply buffer. A gets no answer.
  Check(error == std::errc::io_error, "B missed the vote write error");
  Check(reply.term == 99 && !reply.granted, "B answered A after a failed write");
  CheckStopped(*driver, 2);
  driver.reset();

  Check(disk.term_vote.term == (vote_survives ? 1 : 0), "wrong term on B's disk");
  Check(vote_survives ? disk.term_vote.voted_for == "a" : !disk.term_vote.voted_for, "wrong candidate on B's disk");
  const auto recovered = disk.term_vote;

  // Reopen the same disk. Let C ask first, then let A retry in the same term.
  disk.fail_vote = false;
  disk.fail_vote_sync = false;
  driver = Open(disk, config, apply, 3);

  auto vote_c = vote_a;
  vote_c.route.from = "c";
  Check(!driver->ReceiveVote(4, vote_c, false, reply), "B could not answer C");
  Check(reply.term == 1 && reply.granted == !vote_survives, "B ignored its recovered vote when C asked");
  const bool granted_c = reply.granted;

  Check(!driver->ReceiveVote(5, vote_a, false, reply), "B could not answer A's retry");
  Check(reply.term == 1 && reply.granted == vote_survives, "B changed its vote in term 1");

  std::cout << "Vote: B found term " << recovered.term << ", vote " << recovered.voted_for.value_or("none")
            << ". C gets " << (granted_c ? "yes" : "no") << ", A gets " << (reply.granted ? "yes" : "no") << ".\n";
}

void RecoverAfterPartialFollowerRepair(std::size_t written) {
  Disk disk;
  disk.term_vote.term = 2;
  disk.log = {{.term = 1, .kind = EntryKind::kData, .data = "committed", .voters = {}},
              {.term = 1, .kind = EntryKind::kData, .data = "old", .voters = {}}};

  std::vector<std::string> applied;
  const auto apply = [&](uint64_t index, const LogEntry& entry) {
    Check(index == applied.size() + 1, "A applied an entry out of order");
    applied.push_back(entry.data);
    return std::error_code{};
  };

  // B confirms entry 1. A still has an old command at index 2.
  const ReplicaConfig config{.group_id = "g", .local_peer = "a", .initial_voters = {{"a", "b"}, {}}};
  auto driver = Open(disk, config, apply, 0);

  protocol::AppendHeader append{.route = {.group = "g", .from = "b", .to = "a"},
                                .term = 2,
                                .previous = {.term = 1, .index = 1},
                                .leader_commit = 1};
  protocol::AppendResponse reply{};
  Check(!driver->ReceiveAppend(1, append, {}, reply) && reply.success, "A rejected the matching prefix");
  Check(applied == std::vector<std::string>{"committed"}, "A should apply only entry 1");

  // Cut power after removing the old command and writing zero, one or two replacements.
  constexpr LogEntryView replacement[] = {{.term = 2, .kind = EntryKind::kData, .data = "new"},
                                          {.term = 2, .kind = EntryKind::kData, .data = "next"}};
  append.leader_commit = 3;
  disk.fail_suffix_after = written;
  reply = {.term = 99, .success = false, .last_index = 0};
  const auto error = driver->ReceiveAppend(2, append, replacement, reply);

  Check(error == std::errc::io_error, "A missed the repair error");
  Check(reply.term == 99 && !reply.success, "A answered B after a failed repair");
  Check(applied.size() == 1, "A applied part of the failed repair");
  CheckStopped(*driver, 3);
  driver.reset();

  Check(disk.log.size() == written + 1, "unexpected number of entries after the cut");
  Check(disk.log.front().data == "committed", "repair lost the committed entry");
  for (std::size_t i = 0; i < written; ++i) {
    Check(disk.log[i + 1].data == replacement[i].data, "wrong replacement on disk");
  }

  std::cout << "Repair: A's last entry is " << disk.log.size() << " (" << disk.log.back().data << ")";

  // A lost its in-memory application state. B retries the same two entries.
  disk.fail_suffix_after.reset();
  applied.clear();
  driver = Open(disk, config, apply, 4);
  Check(applied.empty(), "A applied entries before learning the commit index");

  Check(!driver->ReceiveAppend(5, append, replacement, reply) && reply.success, "A rejected the repair retry");
  Check(applied == std::vector<std::string>{"committed", "new", "next"}, "A replayed the wrong commands");
  Check(driver->AppliedIndex() == 3, "A lost track of the last command it applied");

  std::cout << ". After the retry A has applied through index " << driver->AppliedIndex() << ".\n";
}

void RecoverVotersAfterInterruptedFinalAppend(bool final_survives) {
  const VoterConfiguration joint{.peers = {"d", "e", "f"}, .old_peers = {"a", "b", "c"}};
  Disk disk;
  disk.term_vote.term = 1;
  disk.log = {{.term = 1, .kind = EntryKind::kNoOp, .data = {}, .voters = {}},
              {.term = 1, .kind = EntryKind::kConfiguration, .data = {}, .voters = joint},
              {.term = 1, .kind = EntryKind::kNoOp, .data = {}, .voters = {}}};

  std::vector<uint64_t> applied;
  const auto apply = [&](uint64_t index, const LogEntry&) {
    applied.push_back(index);
    return std::error_code{};
  };

  // D replaces entry 3 and writes the final voter list at index 4.
  const ReplicaConfig config{.group_id = "g", .local_peer = "a", .initial_voters = {joint.old_peers, {}}};
  auto driver = Open(disk, config, apply, 0);

  const protocol::AppendHeader append{.route = {.group = "g", .from = "d", .to = "a"},
                                      .term = 2,
                                      .previous = {.term = 1, .index = 2},
                                      .leader_commit = 4};
  const LogEntryView entries[] = {{.term = 2, .kind = EntryKind::kNoOp},
                                  {.term = 2, .kind = EntryKind::kConfiguration, .voters = joint.peers}};

  disk.fail_suffix_after = final_survives ? 2 : 1;
  protocol::AppendResponse reply{.term = 99, .success = false, .last_index = 0};
  const auto error = driver->ReceiveAppend(1, append, entries, reply);

  Check(error == std::errc::io_error, "A missed the voter list write error");
  Check(reply.term == 99 && !reply.success && applied.empty(), "A acted on a failed voter list write");
  CheckStopped(*driver, 2);
  driver.reset();

  // The latest configuration on disk governs voting as soon as A reopens.
  disk.fail_suffix_after.reset();
  driver = Open(disk, config, apply, 3);
  Check(applied.empty(), "A applied entries before D retried");

  ReplicaView view;
  Check(!driver->GetView(view), "A could not read the recovered voters");
  Check(view.configuration_index == (final_survives ? 4 : 2), "A chose the wrong configuration entry");
  Check(view.voters.peers == joint.peers, "A lost the new voters");
  Check(final_survives ? view.voters.old_peers.empty() : view.voters.old_peers == joint.old_peers,
        "A chose the wrong old voters");

  std::cout << "Voters: A found entry " << view.configuration_index << " with "
            << (view.voters.old_peers.empty() ? "DEF" : "ABC and DEF");

  Check(!driver->ReceiveAppend(4, append, entries, reply) && reply.success, "A rejected D's retry");
  Check(!driver->GetView(view), "A could not read the final voters");
  Check(view.configuration_index == 4 && !view.changing_voters, "A did not finish the voter change");
  Check(view.voters.peers == joint.peers && view.voters.old_peers.empty(), "wrong final voters");
  Check(applied == std::vector<uint64_t>{1, 2, 3, 4}, "A replayed the wrong indexes");

  std::cout << ". After the retry A uses entry " << view.configuration_index << ".\n";
}

}  // namespace
}  // namespace quorumkit::raft::test

int main() {
  quorumkit::raft::test::RecoverAfterVoteWriteFailure(false);
  quorumkit::raft::test::RecoverAfterVoteWriteFailure(true);

  for (std::size_t written = 0; written <= 2; ++written) {
    quorumkit::raft::test::RecoverAfterPartialFollowerRepair(written);
  }

  quorumkit::raft::test::RecoverVotersAfterInterruptedFinalAppend(false);
  quorumkit::raft::test::RecoverVotersAfterInterruptedFinalAppend(true);
}
