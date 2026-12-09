#include <cassert>
#include <future>
#include <utility>

#include "memory_storage.hpp"
#include "quorumkit/driver.hpp"

namespace quorumkit {
namespace {

using quorumkit::test::Disk;
using quorumkit::test::MemoryStorage;

constexpr DriverOptions kTiming{.election_timeout_ms = 40, .election_jitter_ms = 0, .heartbeat_ms = 10};

ReplicaConfig Config(std::vector<std::string> peers = {"a", "b"}) {
  return {.group_id = "g", .local_peer = "a", .initial_voters = {.peers = std::move(peers), .old_peers = {}}};
}

void RestoreBeforeTraffic() {
  Disk disk;
  disk.term_vote.term = 4;
  disk.log = {{.term = 3, .kind = EntryKind::kNoOp, .data = {}, .voters = {}},
              {.term = 4, .kind = EntryKind::kData, .data = "committed", .voters = {}},
              {.term = 4, .kind = EntryKind::kData, .data = "uncommitted", .voters = {}}};
  std::vector<int> order;
  Startup startup{.find_snapshot =
                      [&](std::optional<SnapshotMetadata>& snapshot) {
                        order.push_back(1);
                        snapshot =
                            SnapshotMetadata{.position = {.term = 3, .index = 1}, .voters = Config().initial_voters};
                        return std::error_code{};
                      },
                  .prepare =
                      [&] {
                        order.push_back(2);
                        return std::error_code{};
                      },
                  .load_snapshot =
                      [&](const SnapshotMetadata& snapshot) {
                        order.push_back(3);
                        assert(snapshot.position.index == 1 && snapshot.position.term == 3);
                        return std::error_code{};
                      }};
  unsigned applies = 0;
  const auto apply = [&](uint64_t index, const LogEntry& entry) {
    ++applies;
    assert(index == 2 && entry.data == "committed");
    return std::error_code{};
  };
  std::error_code ec;
  auto driver = Driver::Open(Config(), kTiming, std::make_unique<MemoryStorage>(disk), startup, 0, apply, ec);
  assert(driver && !ec && (order == std::vector{1, 2, 3}));
  assert(driver->AppliedIndex() == 1 && applies == 0 && driver->TakeRequests().empty());
  ReplicaView view;
  assert(!driver->GetView(view) && view.snapshot.term == 3 && view.snapshot.index == 1);

  protocol::AppendResponse reply;
  protocol::AppendHeader append{.route = {.group = "g", .from = "b", .to = "a"},
                                .term = 4,
                                .previous = {.term = 2, .index = 1},
                                .leader_commit = 2};
  assert(!driver->ReceiveAppend(1, append, {}, reply) && !reply.success && reply.conflict_start);
  assert(reply.conflict_start->index == 1 && reply.conflict_start->term == 3);
  assert(applies == 0 && driver->AppliedIndex() == 1);

  append.previous = {.term = 4, .index = 3};
  assert(!driver->ReceiveAppend(1, append, {}, reply));
  assert(reply.success && reply.last_index == 3 && driver->AppliedIndex() == 2 && applies == 1);
  assert(!driver->GetView(view) && view.applied == 2 && view.snapshot.index == 1);

  driver.reset();
  startup.load_snapshot = {};
  order.clear();
  assert(!Driver::Open(Config(), kTiming, std::make_unique<MemoryStorage>(disk), startup, 2, apply, ec));
  assert(ec == std::errc::invalid_argument && order == std::vector{1});
}

void RejectUnreadableConfiguration() {
  Disk disk;
  disk.term_vote.term = 2;
  disk.log = {{.term = 1, .kind = EntryKind::kConfiguration, .data = {}, .voters = Config({"a"}).initial_voters},
              {.term = 2, .kind = EntryKind::kConfiguration, .data = {}, .voters = Config().initial_voters}};
  disk.unreadable_kind = 2;

  std::error_code ec;
  const auto open = [&] {
    return Driver::Open(
        Config(), kTiming, std::make_unique<MemoryStorage>(disk), {}, 0,
        [](uint64_t, const LogEntry&) { return std::error_code{}; }, ec);
  };
  assert(!open() && ec == std::errc::illegal_byte_sequence);

  disk.unreadable_kind.reset();
  auto driver = open();
  ReplicaView view;
  assert(driver && !ec && !driver->GetView(view));
  assert(view.configuration_index == 2 && view.voters.peers == Config().initial_voters.peers);
}

void ObserveFollowingBeforeApply() {
  Disk disk;
  std::vector<std::string> events;
  const Startup startup{
      .find_snapshot = {}, .prepare = {}, .load_snapshot = {}, .following_changed = [&](const auto& leader) {
        if (leader) {
          assert(disk.term_vote.term == leader->term);
          events.push_back(leader->peer + ":" + std::to_string(leader->term));
        } else {
          events.emplace_back("stopped");
        }
      }};
  std::error_code ec;
  auto driver = Driver::Open(
      Config({"a", "b", "c"}), kTiming, std::make_unique<MemoryStorage>(disk), startup, 0,
      [&](uint64_t, const LogEntry& record) {
        events.push_back(record.data);
        return std::error_code{};
      },
      ec);
  assert(driver && !ec && events.empty());

  protocol::AppendResponse reply;
  protocol::AppendHeader append{
      .route = {.group = "g", .from = "b", .to = "a"}, .term = 1, .previous = {}, .leader_commit = 1};
  LogEntryView entry{.term = 1, .kind = EntryKind::kData, .data = "first", .voters = {}, .old_voters = {}};
  assert(!driver->ReceiveAppend(1, append, {&entry, 1}, reply) && reply.success);
  assert(!driver->ReceiveAppend(2, append, {&entry, 1}, reply) && reply.success);
  assert((events == std::vector<std::string>{"b:1", "first"}));

  append.route.from = "c";
  append.term = 2;
  append.previous = {.term = 1, .index = 1};
  append.leader_commit = 2;
  entry.term = 2;
  entry.data = "second";
  assert(!driver->ReceiveAppend(3, append, {&entry, 1}, reply) && reply.success);
  assert(!driver->Tick(43));
  assert((events == std::vector<std::string>{"b:1", "first", "c:2", "second", "stopped"}));
}

void ScheduleCampaignDuringHeartbeats() {
  Disk disk;
  disk.term_vote.term = 4;
  std::error_code ec;
  auto driver = Driver::Open(
      Config(), kTiming, std::make_unique<MemoryStorage>(disk), {}, 0,
      [](uint64_t, const LogEntry&) { return std::error_code{}; }, ec);
  assert(driver && !ec);

  assert(!driver->ScheduleCampaign(2, 15, 0, 3));
  assert(driver->NextDeadline() == 17);
  const protocol::AppendHeader heartbeat{
      .route = {.group = "g", .from = "b", .to = "a"}, .term = 4, .previous = {}, .leader_commit = 0};
  protocol::AppendResponse reply;
  assert(!driver->ReceiveAppend(12, heartbeat, {}, reply) && reply.success);
  assert(driver->NextDeadline() == 17);
  assert(!driver->Tick(16) && driver->TakeRequests().empty());
  assert(!driver->Tick(17));
  const auto requests = driver->TakeRequests();
  assert(requests.size() == 1 && requests.front().token.kind == RequestKind::kPreVote);
  assert(disk.term_vote.term == 4 && !disk.term_vote.voted_for);

  assert(!driver->ReceiveAppend(18, heartbeat, {}, reply) && reply.success);
  assert(driver->NextDeadline() == 33);
  assert(!driver->Tick(32) && driver->TakeRequests().empty());
}

void ChangeElectionTiming() {
  Disk disk;
  std::error_code ec;
  auto driver = Driver::Open(
      Config({"a"}), kTiming, std::make_unique<MemoryStorage>(disk), {}, 0,
      [](uint64_t, const LogEntry&) { return std::error_code{}; }, ec);
  assert(driver && !ec && driver->NextDeadline() == 40);
  assert(driver->SetElectionTiming(4, 10, 0, 10) == std::errc::invalid_argument);
  assert(driver->NextDeadline() == 40);

  assert(!driver->SetElectionTiming(5, 15, 0, 3));
  assert(driver->NextDeadline() == 20);
  assert(!driver->Tick(19) && disk.term_vote.term == 0 && disk.log.empty());
  assert(!driver->Tick(20) && disk.term_vote.term == 1);
  assert(driver->NextDeadline() == 23);

  assert(!driver->SetElectionTiming(21, 20, 0, 1));
  assert(driver->NextDeadline() == 22);
  assert(!driver->Tick(22) && disk.term_vote.term == 1 && disk.log.size() == 1);
}

void CatchupUsesElectionTimeout() {
  Disk disk;
  auto options = kTiming;
  options.voter_catchup_timeout_ms = 0;
  std::error_code ec;
  auto driver = Driver::Open(
      Config({"a"}), options, std::make_unique<MemoryStorage>(disk), {}, 0,
      [](uint64_t, const LogEntry&) { return std::error_code{}; }, ec);
  assert(driver && !ec && !driver->Tick(40));

  const auto expect_catchup = [&](bool active) {
    ReplicaView view;
    assert(!driver->GetView(view) && view.leader_ready);
    assert((view.voters.peers == std::vector<std::string>{"a"}));
    assert(view.replication.size() == (active ? 1 : 0));
    assert(disk.log.size() == 1);
  };

  assert(!driver->ChangeVoters(41, 1, {"a", "b"}));
  assert(!driver->SetElectionTiming(42, 60, 0, 10));
  assert(!driver->Tick(80));
  expect_catchup(true);
  assert(!driver->Tick(81));
  expect_catchup(false);

  assert(!driver->ChangeVoters(82, 1, {"a", "b"}));
  assert(!driver->Tick(141));
  expect_catchup(true);
  assert(!driver->Tick(142));
  expect_catchup(false);
}

void EndCatchupOnStepdown(bool by_vote) {
  Disk disk;
  auto timing = kTiming;
  timing.voter_catchup_timeout_ms = 15;
  timing.renew_voter_catchup = true;
  std::error_code ec;
  auto driver = Driver::Open(
      Config(), timing, std::make_unique<MemoryStorage>(disk), {}, 0,
      [](uint64_t, const LogEntry&) { return std::error_code{}; }, ec);
  assert(driver && !ec && !driver->Tick(40));

  const auto complete = [&](RequestKind kind, Reply reply) {
    const auto requests = driver->TakeRequests();
    assert(requests.size() == 1 && requests.front().token.kind == kind && requests.front().token.peer == "b");
    assert(!driver->Complete(40, requests.front().token, &reply));
  };
  complete(RequestKind::kPreVote, protocol::VoteResponse{.term = 0, .granted = true, .previous_term = {}});
  complete(RequestKind::kVote, protocol::VoteResponse{.term = 1, .granted = true, .previous_term = {}});
  complete(RequestKind::kAppend, protocol::AppendResponse{.term = 1, .success = true, .last_index = 1});
  assert(!driver->ChangeVoters(41, 1, {"a", "b", "c"}));

  ReplicaView view;
  assert(!driver->GetView(view) && view.leader_ready && view.changing_voters);
  assert(view.replication.size() == 2 && view.replication.back().peer == "c");

  protocol::AppendHeader append{.route = {.group = "g", .from = "b", .to = "a"},
                                .term = 2,
                                .previous = {.term = 2, .index = 2},
                                .leader_commit = 1};
  protocol::AppendResponse reply;
  if (by_vote) {
    const protocol::VoteRequest vote{.route = append.route, .term = 2, .last_log = {.term = 1, .index = 1}};
    protocol::VoteResponse granted;
    assert(!driver->ReceiveVote(42, vote, false, granted) && granted.granted);
  } else {
    assert(!driver->ReceiveAppend(42, append, {}, reply) && !reply.success && reply.term == 2);
  }

  assert(!driver->GetView(view) && view.role == Role::kFollower && !view.changing_voters);
  assert(view.replication.empty() && driver->TakeRequests().empty());
  assert(view.voters.peers == Config().initial_voters.peers && disk.log.size() == 1);

  append.previous = {.term = 1, .index = 1};
  assert(!driver->ReceiveAppend(56, append, {}, reply) && reply.success && reply.term == 2);
  assert(driver->TakeRequests().empty() && driver->NextDeadline() == 96);
}

void RenewCatchupWhileLearnersRespond(bool all_respond) {
  Disk disk;
  auto options = kTiming;
  options.voter_catchup_timeout_ms = 30;
  options.renew_voter_catchup = true;
  std::error_code ec;
  auto driver = Driver::Open(
      Config({"a"}), options, std::make_unique<MemoryStorage>(disk), {}, 0,
      [](uint64_t, const LogEntry&) { return std::error_code{}; }, ec);
  assert(driver && !ec && !driver->Tick(40));
  assert(!driver->ChangeVoters(41, 1, {"a", "b", "c"}));

  auto requests = driver->TakeRequests();
  assert(requests.size() == 2);
  const Reply reject = protocol::AppendResponse{.term = 1, .success = false, .last_index = 0};
  for (const auto& request : requests) {
    assert(request.token.kind == RequestKind::kAppend);
    if (all_respond || request.token.peer == "b") {
      assert(!driver->Complete(55, request.token, &reject));
    }
  }

  assert(!driver->Tick(71));
  const auto replication_count = [&] {
    ReplicaView view;
    assert(!driver->GetView(view) && view.leader_ready);
    assert((view.voters.peers == std::vector<std::string>{"a"}));
    assert(disk.log.size() == 1);
    return view.replication.size();
  };
  assert(replication_count() == (all_respond ? 2u : 0u));

  if (all_respond) {
    assert(!driver->Tick(100) && replication_count() == 2);
    assert(!driver->Tick(101) && replication_count() == 0);
  }

  LogPosition written;
  assert(!driver->Submit(102, 1, "after timeout", written) && written.index == 2);
}

void WaitForLearnerMatch(uint32_t margin) {
  Disk disk;
  auto timing = kTiming;
  timing.max_entries_per_append = 1;
  timing.voter_catchup_margin = margin;
  std::error_code ec;
  auto driver = Driver::Open(
      Config({"a"}), timing, std::make_unique<MemoryStorage>(disk), {}, 0,
      [](uint64_t, const LogEntry&) { return std::error_code{}; }, ec);
  assert(driver && !ec && !driver->Tick(40));

  LogPosition position;
  assert(!driver->Submit(41, 1, "first", position));
  assert(!driver->Submit(42, 1, "second", position) && position.index == 3);
  assert(!driver->ChangeVoters(43, 1, {"a", "b"}));

  const auto complete = [&](TimeMs now, uint64_t last, bool success) {
    const auto requests = driver->TakeRequests();
    assert(requests.size() == 1 && requests.front().token.peer == "b");
    const auto& append = std::get<protocol::AppendRequest>(requests.front().request);
    if (success) {
      assert(append.header.previous.index + append.entries.size() == last);
    }

    const Reply reply = protocol::AppendResponse{.term = 1, .success = success, .last_index = last, .read_only = {}};
    assert(!driver->Complete(now, requests.front().token, &reply));
  };
  complete(43, 0, false);
  assert(!driver->Tick(53));
  complete(53, 1, true);
  assert(disk.log.size() == 3);
  assert(!driver->Tick(63));
  complete(63, 2, true);
  assert(disk.log.size() == (margin == 0 ? 3u : 4u));

  ReplicaView view;
  assert(!driver->GetView(view) && view.committed == 3 && view.applied == 3 && view.changing_voters);
  assert(!driver->Tick(73));
  complete(73, 3, true);
  assert(disk.log.size() == 4 && disk.log.back().kind == EntryKind::kConfiguration);

  assert(!driver->Tick(83));
  complete(83, 4, true);
  assert(disk.log.size() == 5 && disk.log.back().voters.old_peers.empty());
  assert(!driver->GetView(view) && view.committed == 4 && view.changing_voters);

  assert(!driver->Tick(93));
  complete(93, 5, true);
  assert(!driver->GetView(view) && view.applied == 5 && !view.changing_voters);
  assert((view.voters.peers == std::vector<std::string>{"a", "b"}));
}

void CheckQuorumAfterSlowSnapshot(TimeMs poll_delay, bool learner_replies) {
  Disk disk;
  disk.term_vote.term = 2;
  disk.first = 5;
  auto timing = kTiming;
  timing.send_snapshots = true;
  timing.voter_catchup_margin = 1000;
  const auto config = Config({"a"});
  const Startup startup{.find_snapshot =
                            [&](std::optional<SnapshotMetadata>& snapshot) {
                              snapshot = SnapshotMetadata{.position = {.term = 2, .index = 4},
                                                          .voters = config.initial_voters};
                              return std::error_code{};
                            },
                        .prepare = {},
                        .load_snapshot = [](const SnapshotMetadata&) { return std::error_code{}; }};
  std::error_code ec;
  auto driver = Driver::Open(
      config, timing, std::make_unique<MemoryStorage>(disk), startup, 0,
      [](uint64_t, const LogEntry&) { return std::error_code{}; }, ec);
  assert(driver && !ec && !driver->Tick(40));
  assert(!driver->ChangeVoters(40, 3, {"a", "b"}));

  const auto take = [&](RequestKind kind) {
    const auto requests = driver->TakeRequests();
    assert(requests.size() == 1 && requests.front().token.peer == "b" && requests.front().token.kind == kind);
    return requests.front().token;
  };
  const Reply mismatch = protocol::AppendResponse{.term = 3, .success = false, .last_index = 0};
  assert(!driver->Complete(41, take(RequestKind::kAppend), &mismatch));
  assert(!driver->Tick(50));
  const auto snapshot = take(RequestKind::kSnapshot);

  // The old quorum stays up while the snapshot is in flight. Install
  // completes on the next quorum deadline with an old send timestamp.
  assert(!driver->Tick(80) && !driver->Tick(90));
  const Reply installed = protocol::SnapshotResponse{.term = 3, .success = true};
  assert(!driver->Complete(100, snapshot, &installed));
  ReplicaView view;
  assert(!driver->GetView(view) && view.role == Role::kLeader && !view.voters.old_peers.empty());
  assert(driver->NextDeadline() == 100);

  // The host may finish the joint write after the old deadline.
  // Start the check window when appends can go out under the new voters.
  const auto poll = 100 + poll_delay;
  assert(!driver->Tick(poll));
  assert(!driver->GetView(view) && view.role == Role::kLeader && view.applied == 5);
  const auto joint = take(RequestKind::kAppend);
  if (!learner_replies) {
    assert(!driver->Complete(poll + 39, snapshot, &installed));
    assert(!driver->GetView(view) && view.role == Role::kLeader);
    assert(!driver->Tick(poll + 40));
    assert(!driver->GetView(view) && view.role == Role::kFollower && view.applied == 5);
    return;
  }

  const Reply joint_reply = protocol::AppendResponse{.term = 3, .success = true, .last_index = 6};
  assert(!driver->Complete(poll + 1, joint, &joint_reply));
  assert(!driver->Tick(poll + 10));
  const Reply final_reply = protocol::AppendResponse{.term = 3, .success = true, .last_index = 7};
  assert(!driver->Complete(poll + 11, take(RequestKind::kAppend), &final_reply));
  assert(!driver->GetView(view) && view.role == Role::kLeader && view.applied == 7 && !view.changing_voters);
  assert((view.voters.peers == std::vector<std::string>{"a", "b"}));
}

enum class ConflictReply { kHint, kNoHint, kOutOfRange };

void BacktrackAppend(ConflictReply mode, bool leader_has_conflict_term) {
  constexpr uint64_t kTip = 32;
  const uint64_t shared = leader_has_conflict_term ? 4 : 1;
  Disk local;
  Disk remote;
  local.term_vote.term = remote.term_vote.term = 4;
  for (uint64_t index = 1; index <= kTip; ++index) {
    const uint64_t follower_term = index == 1 ? 1 : 3;
    local.log.push_back(
        {.term = index <= shared ? follower_term : 4, .kind = EntryKind::kNoOp, .data = {}, .voters = {}});
    remote.log.push_back({.term = follower_term, .kind = EntryKind::kNoOp, .data = {}, .voters = {}});
  }

  const auto apply = [](uint64_t, const LogEntry&) { return std::error_code{}; };
  std::error_code ec;
  auto leader = Driver::Open(Config(), kTiming, std::make_unique<MemoryStorage>(local), {}, 0, apply, ec);
  assert(leader && !ec);
  auto config = Config();
  config.local_peer = "b";
  auto follower = Driver::Open(config, kTiming, std::make_unique<MemoryStorage>(remote), {}, 0, apply, ec);
  assert(follower && !ec);

  const auto take = [&](RequestKind kind) {
    auto requests = leader->TakeRequests();
    assert(requests.size() == 1 && requests.front().token.peer == "b" && requests.front().token.kind == kind);
    return std::move(requests.front());
  };
  assert(!leader->Tick(40));
  for (const bool pre_vote : {true, false}) {
    const auto request = take(pre_vote ? RequestKind::kPreVote : RequestKind::kVote);
    protocol::VoteResponse granted;
    assert(!follower->ReceiveVote(40, std::get<protocol::VoteRequest>(request.request), pre_vote, granted));
    assert(granted.granted);
    const Reply reply = granted;
    assert(!leader->Complete(40, request.token, &reply));
  }

  const auto receive = [&](TimeMs now, const protocol::AppendRequest& request) {
    std::vector<LogEntryView> entries;
    for (const auto& entry : request.entries) {
      entries.push_back({.term = entry.term,
                         .kind = entry.kind,
                         .data = entry.data,
                         .voters = entry.voters.peers,
                         .old_voters = entry.voters.old_peers});
    }

    protocol::AppendResponse reply;
    assert(!follower->ReceiveAppend(now, request.header, entries, reply));
    return reply;
  };

  const auto first = take(RequestKind::kAppend);
  const auto& probe = std::get<protocol::AppendRequest>(first.request);
  assert(probe.header.previous.index == kTip);
  auto mismatch = receive(40, probe);
  assert(!mismatch.success && mismatch.last_index == kTip && mismatch.conflict_start);
  assert(mismatch.conflict_start->index == 2 && mismatch.conflict_start->term == 3);
  if (mode == ConflictReply::kNoHint) {
    mismatch.conflict_start.reset();
  } else if (mode == ConflictReply::kOutOfRange) {
    mismatch.conflict_start->index = kTip + 1;
  }

  const Reply rejected = mismatch;
  assert(!leader->Complete(40, first.token, &rejected));
  ReplicaView before;
  assert(!leader->GetView(before) && before.committed == 0 && !before.leader_ready);
  assert(before.replication.front().next_index == (mode == ConflictReply::kHint ? shared + 1 : kTip));

  assert(!leader->Tick(50));
  const auto second = take(RequestKind::kAppend);
  const auto& retry = std::get<protocol::AppendRequest>(second.request);
  assert(!leader->Complete(50, first.token, &rejected));
  assert(retry.header.previous.index == (mode == ConflictReply::kHint ? shared : kTip - 1));
  if (mode != ConflictReply::kHint) {
    assert(!receive(50, retry).success);
    return;
  }

  const auto accepted = receive(50, retry);
  assert(accepted.success && !accepted.conflict_start && accepted.last_index == kTip + 1);
  const Reply replicated = accepted;
  assert(!leader->Complete(50, second.token, &replicated));
  ReplicaView after;
  assert(!leader->GetView(after) && after.committed == kTip + 1 && after.leader_ready);

  // Even a rejection for the current request cannot move behind a match.
  assert(!leader->Tick(60));
  const auto heartbeat = take(RequestKind::kAppend);
  const Reply old_hint = protocol::AppendResponse{
      .term = 5, .success = false, .last_index = kTip + 1, .conflict_start = LogPosition{.term = 3, .index = 2}};
  assert(!leader->Complete(60, heartbeat.token, &old_hint));
  assert(!leader->GetView(after) && after.committed == kTip + 1 && after.replication.front().next_index == kTip + 2);
}

void IgnorePreVoteFromClosedDriver() {
  Disk disk;
  const auto open = [&](TimeMs now) {
    std::error_code ec;
    auto driver = Driver::Open(
        Config(), kTiming, std::make_unique<MemoryStorage>(disk), {}, now,
        [](uint64_t, const LogEntry&) { return std::error_code{}; }, ec);
    assert(driver && !ec);
    return driver;
  };
  const auto pre_vote = [](Driver& driver, TimeMs now) {
    assert(!driver.Tick(now));
    auto requests = driver.TakeRequests();
    assert(requests.size() == 1 && requests.front().token.kind == RequestKind::kPreVote);
    return std::move(requests.front().token);
  };

  auto driver = open(0);
  const auto old = pre_vote(*driver, 40);
  driver.reset();
  driver = open(50);
  const auto current = pre_vote(*driver, 90);
  assert(old.term == current.term && old.round == current.round);

  const Reply granted = protocol::VoteResponse{.term = 0, .granted = true, .previous_term = {}};
  assert(!driver->Complete(91, old, &granted));
  assert(disk.term_vote.term == 0 && driver->TakeRequests().empty());

  assert(!driver->Complete(91, current, &granted));
  const auto votes = driver->TakeRequests();
  assert(disk.term_vote.term == 1 && votes.size() == 1 && votes.front().token.kind == RequestKind::kVote);
}

void ConsumeElectionReplyTickets() {
  Disk disk;
  std::error_code ec;
  auto driver = Driver::Open(
      Config({"a", "b", "c"}), kTiming, std::make_unique<MemoryStorage>(disk), {}, 0,
      [](uint64_t, const LogEntry&) { return std::error_code{}; }, ec);
  assert(driver && !ec);

  const auto take = [&](RequestKind kind) {
    auto out = driver->TakeRequests();
    assert(out.size() == 2 && out[0].token.kind == kind && out[1].token.kind == kind);
    assert(out[0].token.peer == "b" && out[1].token.peer == "c");
    return std::pair{std::move(out[0].token), std::move(out[1].token)};
  };

  assert(!driver->Tick(40));
  const auto [pre_b, pre_c] = take(RequestKind::kPreVote);
  const Reply pre = protocol::VoteResponse{.term = 0, .granted = true, .previous_term = {}};
  auto moved = pre_b;
  moved.peer = pre_c.peer;
  assert(!driver->Complete(41, moved, &pre));
  assert(disk.term_vote.term == 0 && driver->TakeRequests().empty());

  assert(!driver->Complete(41, pre_b, &pre));
  const auto [vote_b, vote_c] = take(RequestKind::kVote);
  assert(disk.term_vote.term == 1 && disk.term_vote.voted_for == "a");

  const Reply vote = protocol::VoteResponse{.term = 1, .granted = true, .previous_term = {}};
  assert(!driver->Complete(42, vote_b, nullptr));
  assert(!driver->Complete(43, vote_b, &vote));
  assert(disk.log.empty() && driver->TakeRequests().empty());

  assert(!driver->Complete(44, vote_c, &vote));
  ReplicaView view;
  assert(!driver->GetView(view) && view.role == Role::kLeader && view.term == 1 && disk.log.size() == 1);
}

void IgnoreAppendReplyFromClosedDriver() {
  Disk disk;
  const auto open = [&](TimeMs now) {
    std::error_code ec;
    auto driver = Driver::Open(
        Config(), kTiming, std::make_unique<MemoryStorage>(disk), {}, now,
        [](uint64_t, const LogEntry&) { return std::error_code{}; }, ec);
    assert(driver && !ec);
    return driver;
  };
  const auto campaign = [](Driver& driver, TimeMs now, uint64_t term) {
    const auto take = [&](RequestKind kind) {
      auto requests = driver.TakeRequests();
      assert(requests.size() == 1 && requests.front().token.kind == kind);
      return std::move(requests.front().token);
    };
    assert(!driver.Tick(now));
    const Reply pre_vote = protocol::VoteResponse{.term = term - 1, .granted = true, .previous_term = {}};
    assert(!driver.Complete(now, take(RequestKind::kPreVote), &pre_vote));
    const Reply vote = protocol::VoteResponse{.term = term, .granted = true, .previous_term = {}};
    assert(!driver.Complete(now, take(RequestKind::kVote), &vote));
    return take(RequestKind::kAppend);
  };

  auto driver = open(0);
  const auto old = campaign(*driver, 40, 1);
  driver.reset();
  driver = open(50);
  const auto current = campaign(*driver, 90, 2);
  assert(old.id == current.id);

  // A reply to the closed leader's request reports the follower's new term.
  const Reply stale = protocol::AppendResponse{.term = 2, .success = false, .last_index = 0};
  assert(!driver->Complete(91, old, &stale));

  const Reply accepted = protocol::AppendResponse{.term = 2, .success = true, .last_index = 2};
  assert(!driver->Complete(91, current, &accepted));
  ReplicaView view;
  assert(!driver->GetView(view) && view.leader_ready && view.committed == 2);
}

void IgnoreSnapshotDownloadFromClosedDriver() {
  Disk disk;
  const auto open = [&](TimeMs now) {
    std::error_code ec;
    auto driver = Driver::Open(
        Config(), kTiming, std::make_unique<MemoryStorage>(disk), {}, now,
        [](uint64_t, const LogEntry&) { return std::error_code{}; }, ec);
    assert(driver && !ec);
    return driver;
  };

  const protocol::SnapshotRequest offer{
      .route = {.group = "g", .from = "b", .to = "a"},
      .term = 2,
      .snapshot = {.position = {.term = 2, .index = 3}, .voters = Config().initial_voters}};
  const auto begin = [&](Driver& driver, TimeMs now) {
    SnapshotAdmission admission;
    assert(!driver.BeginSnapshotInstall(now, offer, [] { return std::error_code{}; }, admission));
    return std::get<uint64_t>(admission);
  };

  auto driver = open(0);
  const auto old = begin(*driver, 1);
  driver.reset();
  driver = open(2);
  const auto current = begin(*driver, 3);

  protocol::SnapshotResponse reply;
  assert(!driver->CompleteSnapshotInstall(4, old, nullptr, reply) && !reply.success);

  bool published = false;
  bool loaded = false;
  const StagedInstall stage{.verify =
                                [&](const auto& expected) {
                                  assert(expected.position.index == 3 && expected.position.term == 2);
                                  assert(expected.voters.peers == offer.snapshot.voters.peers);
                                  return std::error_code{};
                                },
                            .actions = {.publish =
                                            [&] {
                                              published = true;
                                              return std::error_code{};
                                            },
                                        .load =
                                            [&] {
                                              assert(published);
                                              loaded = true;
                                              return std::error_code{};
                                            }}};
  assert(!driver->CompleteSnapshotInstall(5, current, &stage, reply) && reply.success);
  assert(published && loaded && driver->AppliedIndex() == 3);
}

void ReopenAfterSecondSnapshotLoadFailure() {
  Disk disk;
  disk.term_vote.term = 2;
  disk.log = {{.term = 1, .kind = EntryKind::kData, .data = "one", .voters = {}},
              {.term = 2, .kind = EntryKind::kData, .data = "two", .voters = {}},
              {.term = 2, .kind = EntryKind::kData, .data = "three", .voters = {}},
              {.term = 2, .kind = EntryKind::kData, .data = "old four", .voters = {}}};
  std::optional<SnapshotMetadata> published;
  std::vector<std::string> state;
  const Startup startup{.find_snapshot =
                            [&](std::optional<SnapshotMetadata>& snapshot) {
                              snapshot = published;
                              return std::error_code{};
                            },
                        .prepare = {},
                        .load_snapshot =
                            [&](const SnapshotMetadata& snapshot) {
                              assert(snapshot.position.index == 4 && snapshot.position.term == 3);
                              state = {"one", "two", "three", "new four"};
                              return std::error_code{};
                            }};
  const auto open = [&](TimeMs now) {
    std::error_code ec;
    auto driver = Driver::Open(
        Config(), kTiming, std::make_unique<MemoryStorage>(disk), startup, now,
        [&](uint64_t index, const LogEntry& entry) {
          assert(index == state.size() + 1);
          state.push_back(entry.data);
          return std::error_code{};
        },
        ec);
    assert(driver && !ec);
    return driver;
  };
  auto driver = open(0);
  const std::error_code load_error = std::make_error_code(std::errc::io_error);
  const auto install = [&](TimeMs now, const SnapshotMetadata& image, bool fail, protocol::SnapshotResponse& reply) {
    const protocol::SnapshotRequest offer{
        .route = {.group = "g", .from = "b", .to = "a"}, .term = image.position.term, .snapshot = image};
    SnapshotAdmission admission;
    assert(!driver->BeginSnapshotInstall(now, offer, [] { return std::error_code{}; }, admission));

    const StagedInstall stage{.verify =
                                  [&](const SnapshotMetadata& expected) {
                                    assert(expected.position.index == image.position.index);
                                    assert(expected.position.term == image.position.term);
                                    assert(expected.voters.peers == image.voters.peers);
                                    return std::error_code{};
                                  },
                              .actions = {.publish =
                                              [&] {
                                                published = image;
                                                return std::error_code{};
                                              },
                                          .load =
                                              [&] {
                                                assert(disk.first == image.position.index + 1);
                                                state = {"one", "two"};
                                                return fail ? load_error : std::error_code{};
                                              }}};
    return driver->CompleteSnapshotInstall(now, std::get<uint64_t>(admission), &stage, reply);
  };

  protocol::SnapshotResponse reply;
  const SnapshotMetadata first{.position = {.term = 2, .index = 2}, .voters = Config().initial_voters};
  assert(!install(1, first, false, reply) && reply.success);
  assert(disk.log.size() == 2 && driver->AppliedIndex() == 2);

  protocol::AppendResponse append_reply;
  protocol::AppendHeader append{.route = {.group = "g", .from = "b", .to = "a"},
                                .term = 2,
                                .previous = {.term = 2, .index = 3},
                                .leader_commit = 3};
  assert(!driver->ReceiveAppend(2, append, {}, append_reply) && append_reply.success);
  assert(state == (std::vector<std::string>{"one", "two", "three"}));

  const SnapshotMetadata second{.position = {.term = 3, .index = 4}, .voters = Config({"b", "c"}).initial_voters};
  reply = {.term = 99, .success = false};
  assert(install(3, second, true, reply) == load_error);
  assert(reply.term == 99 && !reply.success);
  assert(disk.log.empty() && disk.term_vote.term == 3);
  ReplicaView view;
  assert(driver->GetView(view) == load_error && driver->TakeRequests().empty());
  driver.reset();

  driver = open(4);
  assert(!driver->GetView(view) && view.committed == 4 && view.applied == 4);
  assert(view.voters.peers == second.voters.peers && view.voters.old_peers.empty());
  append.term = 3;
  append.previous = second.position;
  append.leader_commit = 5;
  const LogEntryView entry{.term = 3, .kind = EntryKind::kData, .data = "five", .voters = {}};
  assert(!driver->ReceiveAppend(5, append, std::span{&entry, 1}, append_reply) && append_reply.success);
  assert(state == (std::vector<std::string>{"one", "two", "three", "new four", "five"}));
}

void RejectReadQuorumFromAnotherDriver() {
  Disk first;
  Disk second;
  const auto apply = [](uint64_t, const LogEntry&) { return std::error_code{}; };
  std::error_code ec;
  auto sender = Driver::Open(Config({"a"}), kTiming, std::make_unique<MemoryStorage>(first), {}, 0, apply, ec);
  auto other = Driver::Open(Config({"a"}), kTiming, std::make_unique<MemoryStorage>(second), {}, 0, apply, ec);
  assert(sender && other && !ec && !sender->Tick(40) && !other->Tick(40));

  ReadQuorum read;
  assert(!sender->BeginReadQuorum(40, 1, read));
  assert(!sender->CheckReadQuorum(read));
  assert(other->CheckReadQuorum(read) == std::errc::operation_not_permitted);
}

void ReportReplicationErrors() {
  Disk disk;
  disk.term_vote.term = 2;
  disk.first = 5;
  auto timing = kTiming;
  timing.send_snapshots = true;
  const Startup startup{.find_snapshot =
                            [](std::optional<SnapshotMetadata>& snapshot) {
                              snapshot = SnapshotMetadata{.position = {.term = 2, .index = 4},
                                                          .voters = Config().initial_voters};
                              return std::error_code{};
                            },
                        .prepare = {},
                        .load_snapshot = [](const SnapshotMetadata&) { return std::error_code{}; }};
  std::error_code ec;
  auto driver = Driver::Open(
      Config(), timing, std::make_unique<MemoryStorage>(disk), startup, 0,
      [](uint64_t, const LogEntry&) { return std::error_code{}; }, ec);
  assert(driver && !ec && !driver->Tick(40));

  const auto token = [&](RequestKind kind) {
    const auto requests = driver->TakeRequests();
    assert(requests.size() == 1 && requests.front().token.peer == "b" && requests.front().token.kind == kind);
    return requests.front().token;
  };
  const auto progress_is = [&](int errors, std::optional<TimeMs> sent) {
    ReplicaView view;
    assert(!driver->GetView(view) && view.replication.size() == 1);
    const auto& peer = view.replication.front();
    return peer.consecutive_errors == errors && peer.last_append_send_ms == sent;
  };

  const Reply pre_vote = protocol::VoteResponse{.term = 2, .granted = true, .previous_term = {}};
  const Reply vote = protocol::VoteResponse{.term = 3, .granted = true, .previous_term = {}};
  assert(!driver->Complete(40, token(RequestKind::kPreVote), &pre_vote));
  assert(!driver->Complete(40, token(RequestKind::kVote), &vote) && progress_is(0, {}));

  const auto lost = token(RequestKind::kAppend);
  assert(!driver->Complete(40, lost, nullptr) && progress_is(1, {}));
  assert(!driver->Tick(50));

  const Reply mismatch = protocol::AppendResponse{.term = 3, .success = false, .last_index = 0};
  assert(!driver->Complete(50, lost, &mismatch, 900) && progress_is(1, {}));
  assert(driver->Complete(50, token(RequestKind::kAppend), &vote) == std::errc::bad_message && progress_is(2, {}));

  const Reply old_term = protocol::AppendResponse{.term = 2, .success = false, .last_index = 0};
  assert(!driver->Tick(60));
  assert(!driver->Complete(60, token(RequestKind::kAppend), &old_term, 910) && progress_is(0, {}));

  assert(!driver->Tick(70));
  assert(!driver->Complete(71, token(RequestKind::kAppend), &mismatch, 920) && progress_is(0, 920));
  assert(!driver->Tick(80));
  assert(!driver->Complete(80, token(RequestKind::kSnapshot), nullptr) && progress_is(1, 920));

  const Reply installed = protocol::SnapshotResponse{.term = 3, .success = true};
  assert(!driver->Tick(90));
  assert(!driver->Complete(90, token(RequestKind::kSnapshot), &installed, 940) && progress_is(1, 920));

  const Reply appended = protocol::AppendResponse{.term = 3, .success = true, .last_index = 5};
  assert(!driver->Tick(100));
  const auto append = token(RequestKind::kAppend);
  assert(!driver->Complete(101, append, &appended, 950) && progress_is(0, 950));
}

void CountOnlyTheSentAppendPrefix() {
  Disk disk;
  std::vector<std::string> applied;
  std::error_code ec;
  auto driver = Driver::Open(
      Config(), kTiming, std::make_unique<MemoryStorage>(disk), {}, 0,
      [&](uint64_t, const LogEntry& entry) {
        if (entry.kind == EntryKind::kData) {
          applied.push_back(entry.data);
        }
        return std::error_code{};
      },
      ec);
  assert(driver && !ec && !driver->Tick(40));

  const auto take = [&](RequestKind kind) {
    auto requests = driver->TakeRequests();
    assert(requests.size() == 1 && requests.front().token.kind == kind);
    return std::move(requests.front());
  };
  const Reply pre_vote = protocol::VoteResponse{.term = 0, .granted = true, .previous_term = {}};
  const Reply vote = protocol::VoteResponse{.term = 1, .granted = true, .previous_term = {}};
  assert(!driver->Complete(40, take(RequestKind::kPreVote).token, &pre_vote));
  assert(!driver->Complete(40, take(RequestKind::kVote).token, &vote));

  // The follower reports a longer tip. Only the sent prefix can count.
  const Reply success = protocol::AppendResponse{.term = 1, .success = true, .last_index = 100};
  assert(!driver->Complete(40, take(RequestKind::kAppend).token, &success));
  LogPosition first, second;
  assert(!driver->Submit(41, 1, "first", first));
  const auto sent = take(RequestKind::kAppend);
  assert(!driver->Submit(42, 1, "second", second) && driver->TakeRequests().empty());
  assert(!driver->Complete(43, sent.token, &success));
  assert(driver->AppliedIndex() == first.index && applied == std::vector<std::string>{"first"});

  assert(!driver->Tick(52));
  const auto later = take(RequestKind::kAppend);
  const auto& append = std::get<protocol::AppendRequest>(later.request);
  assert(append.header.previous.index == first.index && append.header.previous.term == first.term);
  assert(append.entries.size() == 1 && append.entries.front().data == "second");

  const Reply rejected = protocol::AppendResponse{.term = 1, .success = false, .last_index = 0};
  assert(!driver->Complete(52, sent.token, &rejected));
  assert(!driver->Complete(52, sent.token, &success));
  assert(driver->AppliedIndex() == first.index);

  assert(!driver->Complete(53, later.token, &success));
  assert(driver->AppliedIndex() == second.index && (applied == std::vector<std::string>{"first", "second"}));
}

void ReadOnlyFollowers() {
  Disk disk;
  std::error_code ec;
  auto driver = Driver::Open(
      Config({"a", "b", "c"}), kTiming, std::make_unique<MemoryStorage>(disk), {}, 0,
      [](uint64_t, const LogEntry&) { return std::error_code{}; }, ec);
  assert(driver && !ec && !driver->Tick(40));

  const auto grant = [&](RequestKind kind, uint64_t term) {
    const auto requests = driver->TakeRequests();
    assert(requests.size() == 2);
    const auto& token = requests.front().token;
    assert(token.peer == "b" && token.kind == kind);
    const Reply reply = protocol::VoteResponse{.term = term, .granted = true, .previous_term = {}};
    assert(!driver->Complete(40, token, &reply));
  };
  grant(RequestKind::kPreVote, 0);
  grant(RequestKind::kVote, 1);

  const auto ack = [&](TimeMs now, const OutboundRequest& sent, std::optional<bool> read_only) {
    const auto& request = std::get<protocol::AppendRequest>(sent.request);
    const Reply reply = protocol::AppendResponse{.term = 1,
                                                 .success = true,
                                                 .last_index = request.header.previous.index + request.entries.size(),
                                                 .read_only = read_only};
    assert(!driver->Complete(now, sent.token, &reply));
  };
  for (const auto& sent : driver->TakeRequests()) {
    ack(40, sent, {});
  }

  assert(!driver->Tick(50));
  const auto heartbeats = driver->TakeRequests();
  assert(heartbeats.size() == 2);
  LogPosition position;
  assert(!driver->Submit(51, 1, "before", position) && driver->TakeRequests().empty());
  for (const auto& sent : heartbeats) {
    ack(52, sent, sent.token.peer == "b");
  }

  assert(!driver->Tick(61));
  const auto prefix = driver->TakeRequests();
  assert(prefix.size() == 2);
  for (const auto& sent : prefix) {
    const auto& entries = std::get<protocol::AppendRequest>(sent.request).entries;
    assert(entries.size() == 1 && entries.front().data == "before");
    ack(61, sent, false);
  }

  assert(!driver->Submit(62, 1, "later", position));
  ReplicaView view;
  assert(!driver->GetView(view) && view.replication.size() == 2);
  const auto& paused = view.replication.front();
  const auto& active = view.replication.back();
  assert(paused.peer == "b" && paused.next_index == position.index && paused.read_only_from == position.index);
  assert(paused.append_entries == 0 && !paused.installing_snapshot);
  assert(active.peer == "c" && active.next_index == position.index && !active.read_only_from);
  assert(active.append_entries == 1 && !active.installing_snapshot);

  const auto suffix = driver->TakeRequests();
  assert(suffix.size() == 2);
  for (const auto& sent : suffix) {
    const auto& entries = std::get<protocol::AppendRequest>(sent.request).entries;
    assert(entries.size() == (sent.token.peer == "b" ? 0 : 1));
    ack(62, sent, {});
  }

  assert(!driver->Tick(72));
  for (const auto& sent : driver->TakeRequests()) {
    ack(72, sent, true);
  }
  assert(!driver->GetView(view) && view.read_only && view.leader_ready);
  assert(driver->Submit(73, 1, "blocked", position) == std::errc::read_only_file_system);
  assert(disk.log.size() == 3);

  assert(!driver->Tick(82));
  for (const auto& sent : driver->TakeRequests()) {
    ack(82, sent, false);
  }
  assert(!driver->GetView(view) && !view.read_only);
  assert(!driver->Submit(83, 1, "resumed", position));
  const auto resumed = driver->TakeRequests();
  assert(resumed.size() == 2);
  const auto& restored = std::get<protocol::AppendRequest>(resumed.front().request).entries;
  assert(resumed.front().token.peer == "b" && restored.size() == 2);
  assert(restored[0].data == "later" && restored[1].data == "resumed");
  for (const auto& sent : resumed) {
    ack(83, sent, false);
  }

  assert(!driver->ChangeVoters(84, 1, {"a", "b", "c", "d"}));
  assert(!driver->GetView(view) && view.replication.size() == 3);
  assert(view.replication.back().peer == "d" && view.voters.peers.size() == 3);
  assert(!driver->CancelVoterCatchup(85, 1));
  assert(!driver->GetView(view) && view.replication.size() == 2);
}

void WaitForReadBarrier() {
  Disk disk;
  std::vector<std::string> data;
  std::error_code ec;
  auto driver = Driver::Open(
      Config(), kTiming, std::make_unique<MemoryStorage>(disk), {}, 0,
      [&](uint64_t, const LogEntry& entry) {
        if (entry.kind == EntryKind::kData) {
          data.push_back(entry.data);
        }
        return std::error_code{};
      },
      ec);
  assert(driver && !ec);

  ReadBarrier barrier;
  assert(driver->CheckReadBarrier(barrier) == std::errc::operation_not_permitted);
  assert(driver->AppendReadBarrier(0, 0, barrier) == std::errc::operation_not_permitted);
  assert(!driver->Tick(40));
  for (const auto term : {0u, 1u}) {
    const auto election = driver->TakeRequests();
    assert(election.size() == 1);
    const Reply vote = protocol::VoteResponse{.term = term, .granted = true, .previous_term = {}};
    assert(!driver->Complete(40, election.front().token, &vote));
  }

  const auto ack = [&](TimeMs now, const std::vector<OutboundRequest>& requests, uint64_t index) {
    assert(requests.size() == 1 && requests.front().token.kind == RequestKind::kAppend);
    const auto& append = std::get<protocol::AppendRequest>(requests.front().request);
    assert(append.header.previous.index + append.entries.size() == index);
    const Reply reply = protocol::AppendResponse{.term = 1, .success = true, .last_index = index, .read_only = {}};
    assert(!driver->Complete(now, requests.front().token, &reply));
  };
  ack(40, driver->TakeRequests(), 1);

  LogPosition write;
  assert(!driver->Submit(41, 1, "value", write));
  const auto sent = driver->TakeRequests();
  assert(!driver->AppendReadBarrier(41, 1, barrier));
  const auto position = barrier.Position();
  assert(position.index == write.index + 1 && position.term == 1);
  assert(driver->TakeRequests().empty() && data.empty());
  assert(driver->CheckReadBarrier(barrier) == std::errc::resource_unavailable_try_again);

  ack(42, sent, write.index);
  assert(data == std::vector<std::string>{"value"});
  assert(driver->CheckReadBarrier(barrier) == std::errc::resource_unavailable_try_again);
  assert(!driver->Tick(51));
  const auto requests = driver->TakeRequests();
  assert(requests.size() == 1);
  const auto& append = std::get<protocol::AppendRequest>(requests.front().request);
  assert(append.entries.size() == 1 && append.entries.front().kind == EntryKind::kNoOp);
  ack(51, requests, position.index);
  assert(!driver->CheckReadBarrier(barrier) && driver->AppliedIndex() == position.index);
  assert(data == std::vector<std::string>{"value"});

  Disk other_disk;
  auto other = Driver::Open(
      Config({"a"}), kTiming, std::make_unique<MemoryStorage>(other_disk), {}, 0,
      [](uint64_t, const LogEntry&) { return std::error_code{}; }, ec);
  assert(other && !ec && !other->Tick(40));
  assert(!other->Submit(41, 1, "other value", write));
  ReadBarrier other_barrier;
  assert(!other->AppendReadBarrier(41, 1, other_barrier) && !other->CheckReadBarrier(other_barrier));
  assert(other_barrier.Position().term == position.term && other_barrier.Position().index == position.index);
  assert(other->CheckReadBarrier(barrier) == std::errc::operation_not_permitted);

  protocol::AppendResponse response;
  const protocol::AppendHeader later{.route = {.group = "g", .from = "b", .to = "a"},
                                     .term = 2,
                                     .previous = position,
                                     .leader_commit = position.index};
  assert(!driver->ReceiveAppend(52, later, {}, response) && response.success);
  assert(driver->CheckReadBarrier(barrier) == std::errc::operation_not_permitted);
}

void WaitForReadQuorum() {
  Disk disk;
  std::error_code ec;
  auto driver = Driver::Open(
      Config(), kTiming, std::make_unique<MemoryStorage>(disk), {}, 0,
      [](uint64_t, const LogEntry&) { return std::error_code{}; }, ec);
  assert(driver && !ec && !driver->Tick(40));

  for (const auto term : {0u, 1u}) {
    const auto election = driver->TakeRequests();
    assert(election.size() == 1);
    const Reply vote = protocol::VoteResponse{.term = term, .granted = true, .previous_term = {}};
    assert(!driver->Complete(40, election.front().token, &vote));
  }

  const auto ack = [&](TimeMs now, const std::vector<OutboundRequest>& requests, bool success) {
    assert(requests.size() == 1 && requests.front().token.kind == RequestKind::kAppend);
    const auto& append = std::get<protocol::AppendRequest>(requests.front().request);
    const Reply reply = protocol::AppendResponse{.term = 1,
                                                 .success = success,
                                                 .last_index = append.header.previous.index + append.entries.size(),
                                                 .read_only = {}};
    assert(!driver->Complete(now, requests.front().token, &reply));
  };

  ReadQuorum read;
  assert(driver->BeginReadQuorum(40, 1, read) == std::errc::resource_unavailable_try_again);
  ack(40, driver->TakeRequests(), true);

  assert(!driver->Tick(50));
  const auto queued = driver->TakeRequests();
  assert(!driver->BeginReadQuorum(50, 1, read) && driver->TakeRequests().empty());
  ack(51, queued, true);
  assert(driver->CheckReadQuorum(read) == std::errc::resource_unavailable_try_again);

  assert(!driver->Tick(60));
  const auto rejected = driver->TakeRequests();
  ack(61, rejected, false);
  ack(61, rejected, true);
  assert(driver->CheckReadQuorum(read) == std::errc::resource_unavailable_try_again);

  assert(!driver->Tick(70));
  ack(71, driver->TakeRequests(), true);
  assert(!driver->CheckReadQuorum(read) && disk.log.size() == 1);

  ReadQuorum later;
  assert(!driver->BeginReadQuorum(71, 1, later));
  assert(driver->CheckReadQuorum(later) == std::errc::resource_unavailable_try_again);
  ack(72, driver->TakeRequests(), true);
  assert(!driver->CheckReadQuorum(later));

  assert(!driver->ChangeVoters(73, 1, {"a", "b", "c"}));
  assert(driver->CheckReadQuorum(later) == std::errc::operation_not_permitted);
  assert(driver->BeginReadQuorum(73, 1, read) == std::errc::operation_in_progress);
  assert(!driver->CancelVoterCatchup(74, 1));
  const auto canceled = driver->TakeRequests();
  assert(canceled.size() == 2);
  for (const auto& request : canceled) {
    ack(74, {request}, true);
  }

  assert(!driver->CheckReadQuorum(later));

  assert(!driver->ChangeVoters(75, 1, {"a"}));
  ack(76, driver->TakeRequests(), true);
  ReplicaView view;
  assert(!driver->GetView(view));
  assert(!view.changing_voters && view.term == 1 && view.configuration_index == 3);
  assert(view.voters.peers == std::vector<std::string>{"a"} && view.applied == 3);
  assert(driver->CheckReadQuorum(later) == std::errc::operation_not_permitted);

  ReadQuorum current;
  assert(!driver->BeginReadQuorum(77, 1, current) && driver->TakeRequests().empty());
  assert(!driver->CheckReadQuorum(current));

  protocol::AppendResponse response;
  const protocol::AppendHeader new_leader{
      .route = {.group = "g", .from = "b", .to = "a"}, .term = 2, .previous = {1, 3}, .leader_commit = 3};
  assert(!driver->ReceiveAppend(78, new_leader, {}, response) && response.success);
  assert(driver->CheckReadQuorum(current) == std::errc::operation_not_permitted);
}

void ReadAppliedData() {
  Disk disk;
  disk.term_vote.term = 4;
  disk.log = {{.term = 1, .kind = EntryKind::kNoOp, .data = {}, .voters = {}},
              {.term = 2, .kind = EntryKind::kConfiguration, .data = {}, .voters = Config().initial_voters},
              {.term = 3, .kind = EntryKind::kData, .data = "applied", .voters = {}},
              {.term = 3, .kind = EntryKind::kNoOp, .data = {}, .voters = {}},
              {.term = 4, .kind = EntryKind::kData, .data = "uncommitted", .voters = {}}};
  std::error_code ec;
  auto driver = Driver::Open(
      Config(), kTiming, std::make_unique<MemoryStorage>(disk), {}, 0,
      [](uint64_t, const LogEntry&) { return std::error_code{}; }, ec);
  assert(driver && !ec);

  std::optional<AppliedData> result;
  assert(driver->ReadAppliedData(0, result) == std::errc::invalid_argument);
  assert(!driver->ReadAppliedData(3, result) && !result);

  protocol::AppendResponse reply;
  const protocol::AppendHeader append{.route = {.group = "g", .from = "b", .to = "a"},
                                      .term = 4,
                                      .previous = {.term = 4, .index = 5},
                                      .leader_commit = 4};
  assert(!driver->ReceiveAppend(1, append, {}, reply) && reply.success);
  assert(!driver->ReadAppliedData(1, result) && result);
  assert(result->position.index == 3 && result->position.term == 3 && result->data == "applied");
  assert(!driver->ReadAppliedData(4, result) && !result);
  assert(!driver->ReadAppliedData(5, result) && !result);

  assert(!driver->SaveSnapshot(2, [](const SnapshotMetadata& metadata) {
    assert(metadata.position.index == 4);
    return SnapshotPublication{.error = {}, .published = true};
  }));
  assert(driver->ReadAppliedData(3, result) == std::errc::result_out_of_range);
  assert(driver->ReadAppliedData(4, result) == std::errc::result_out_of_range);
  assert(!driver->ReadAppliedData(5, result) && !result);
}

void CaptureUpdatesSnapshotPosition() {
  Disk disk;
  std::error_code ec;
  auto driver = Driver::Open(
      Config({"a"}), kTiming, std::make_unique<MemoryStorage>(disk), {}, 0,
      [](uint64_t, const LogEntry&) { return std::error_code{}; }, ec);
  assert(driver && !ec && !driver->Tick(40));

  ReplicaView view;
  assert(!driver->GetView(view) && view.snapshot.index == 0 && view.snapshot.term == 0 && view.applied == 1);
  assert(view.configuration_index == 0);
  const LogPosition position{.term = view.term, .index = view.applied};

  ReadQuorum before;
  assert(!driver->BeginReadQuorum(40, position.term, before) && !driver->CheckReadQuorum(before));
  assert(!driver->SaveSnapshot(41, [&](const SnapshotMetadata& metadata) {
    assert(metadata.position.index == position.index && metadata.position.term == position.term);
    return SnapshotPublication{.error = {}, .published = true};
  }));

  assert(!driver->GetView(view) && view.snapshot.index == position.index && view.snapshot.term == position.term);
  assert(disk.first == position.index + 1 && disk.log.empty());
  assert(view.configuration_index == position.index && view.term == position.term);
  assert(driver->CheckReadQuorum(before) == std::errc::operation_not_permitted);

  ReadQuorum after;
  assert(!driver->BeginReadQuorum(42, position.term, after) && !driver->CheckReadQuorum(after));
}

void ElectWithFollower(Driver& leader, Driver& follower, TimeMs now) {
  assert(!leader.Tick(now));
  for (const bool pre_vote : {true, false}) {
    const auto election = leader.TakeRequests();
    assert(election.size() == 1);
    protocol::VoteResponse vote;
    assert(!follower.ReceiveVote(now, std::get<protocol::VoteRequest>(election.front().request), pre_vote, vote));
    assert(vote.granted);
    const Reply reply = vote;
    assert(!leader.Complete(now, election.front().token, &reply));
  }
}

void ReplicateToFollower(Driver& leader, Driver& follower, TimeMs receive, TimeMs complete) {
  const auto requests = leader.TakeRequests();
  assert(requests.size() == 1);
  const auto& append = std::get<protocol::AppendRequest>(requests.front().request);
  std::vector<LogEntryView> views;
  for (const auto& entry : append.entries) {
    views.push_back({.term = entry.term,
                     .kind = entry.kind,
                     .data = entry.data,
                     .voters = entry.voters.peers,
                     .old_voters = entry.voters.old_peers});
  }

  protocol::AppendResponse response;
  assert(!follower.ReceiveAppend(receive, append.header, views, response) && response.success);
  const Reply reply = response;
  assert(!leader.Complete(complete, requests.front().token, &reply));
}

void CompleteOverlappingAppends(std::size_t flights, std::size_t pending_entries) {
  Disk leader_disk;
  Disk follower_disk;
  auto timing = kTiming;
  timing.max_entries_per_append = 1;
  timing.max_append_flights = flights;
  timing.max_pending_append_entries = pending_entries;

  std::vector<std::string> applied;
  const auto apply = [&](uint64_t, const LogEntry& entry) {
    if (entry.kind == EntryKind::kData) {
      applied.push_back(entry.data);
    }
    return std::error_code{};
  };
  auto follower_config = Config();
  follower_config.local_peer = "b";
  std::error_code ec;
  auto leader = Driver::Open(Config(), timing, std::make_unique<MemoryStorage>(leader_disk), {}, 0, apply, ec);
  const auto open_follower = [&](TimeMs now) {
    return Driver::Open(
        follower_config, timing, std::make_unique<MemoryStorage>(follower_disk), {}, now,
        [](uint64_t, const LogEntry&) { return std::error_code{}; }, ec);
  };
  auto follower = open_follower(0);
  assert(leader && follower && !ec);
  ElectWithFollower(*leader, *follower, 40);
  ReplicateToFollower(*leader, *follower, 40, 40);

  const auto take = [&](uint64_t previous, std::string_view data) {
    auto requests = leader->TakeRequests();
    assert(requests.size() == 1);
    auto request = std::move(requests.front());
    const auto& append = std::get<protocol::AppendRequest>(request.request);
    assert(append.header.previous.index == previous && append.entries.size() == 1 && append.entries[0].data == data);
    return request;
  };
  const auto deliver = [&](TimeMs now, const OutboundRequest& request, bool success) -> Reply {
    const auto& append = std::get<protocol::AppendRequest>(request.request);
    const LogEntryView view{.term = append.entries[0].term, .kind = EntryKind::kData, .data = append.entries[0].data};
    protocol::AppendResponse response;
    assert(!follower->ReceiveAppend(now, append.header, {&view, 1}, response) && response.success == success);
    return response;
  };

  LogPosition one, two, three, four;
  assert(!leader->Submit(41, 1, "one", one));
  const auto first = take(1, "one");
  ReadQuorum read;
  assert(!leader->BeginReadQuorum(41, 1, read) && leader->TakeRequests().empty());
  assert(!leader->Submit(42, 1, "two", two));
  const auto second = take(one.index, "two");
  assert(!leader->Submit(43, 1, "three", three));
  const auto third = take(two.index, "three");
  assert(!leader->Submit(44, 1, "four", four) && leader->TakeRequests().empty());
  assert(leader->AppliedIndex() == 1 && leader->CheckReadQuorum(read) == std::errc::resource_unavailable_try_again);

  // Hold a rejection for the second append. Retry delivery of that packet
  // after its predecessor arrives. Count the third reply first.
  const auto late_rejection = deliver(44, second, false);
  const auto late_success = deliver(45, first, true);
  (void)deliver(46, second, true);
  const auto success = deliver(47, third, true);
  assert(!leader->Complete(47, third.token, &success));
  assert(leader->AppliedIndex() == three.index && !leader->CheckReadQuorum(read));
  assert(!leader->Complete(48, second.token, &late_rejection));
  assert(!leader->Complete(49, first.token, &late_success));
  assert(!leader->Complete(50, third.token, &success));
  assert(leader->AppliedIndex() == three.index && !leader->CheckReadQuorum(read));
  assert((applied == std::vector<std::string>{"one", "two", "three"}));

  assert(!leader->Tick(54));
  const auto fourth = take(three.index, "four");
  const Reply old_term = protocol::AppendResponse{.term = 0, .success = true, .last_index = four.index};
  assert(!leader->Complete(55, fourth.token, &old_term) && leader->AppliedIndex() == three.index);
  assert(!leader->Tick(64));
  const auto retry = take(three.index, "four");
  const auto last = deliver(65, retry, true);
  assert(!leader->Complete(65, retry.token, &last));
  assert(leader->AppliedIndex() == four.index && applied.back() == "four");

  // Losing an earlier append leaves a gap for later packets. Probe from
  // the last durable match once the outstanding appends have completed.
  LogPosition five, six, seven;
  assert(!leader->Submit(66, 1, "five", five));
  const auto lost = take(four.index, "five");
  assert(!leader->Submit(67, 1, "six", six));
  const auto missing_prefix = take(five.index, "six");
  const auto rejected = deliver(68, missing_prefix, false);
  assert(!leader->Complete(68, missing_prefix.token, &rejected));
  assert(!leader->Submit(69, 1, "seven", seven) && leader->TakeRequests().empty());
  assert(!leader->Complete(70, lost.token, nullptr));
  assert(leader->AppliedIndex() == four.index);

  follower.reset();
  follower = open_follower(71);
  assert(follower && !ec);
  assert(!leader->Tick(79));
  const auto probe = take(four.index, "five");
  assert(!leader->Tick(89) && leader->TakeRequests().empty());
  const auto repaired = deliver(90, probe, true);
  assert(!leader->Complete(90, probe.token, &repaired));
  assert(leader->AppliedIndex() == five.index && applied.back() == "five");

  assert(!leader->Tick(99));
  const auto next = take(five.index, "six");
  const auto appended = deliver(100, next, true);
  assert(!leader->Complete(100, missing_prefix.token, &rejected));
  assert(leader->AppliedIndex() == five.index);
  assert(!leader->Complete(100, next.token, &appended));
  assert(leader->AppliedIndex() == six.index && applied.back() == "six");
}

void DrainAppendsBeforeSnapshotFallback() {
  Disk disk;
  auto timing = kTiming;
  timing.max_entries_per_append = 1;
  timing.max_append_flights = 2;
  std::error_code ec;
  auto driver = Driver::Open(
      Config({"a", "b", "c"}), timing, std::make_unique<MemoryStorage>(disk), {}, 0,
      [](uint64_t, const LogEntry&) { return std::error_code{}; }, ec);
  assert(driver && !ec && !driver->Tick(40));

  const auto take_both = [&](RequestKind kind) {
    auto requests = driver->TakeRequests();
    assert(requests.size() == 2 && requests[0].token.peer == "b" && requests[1].token.peer == "c");
    assert(requests[0].token.kind == kind && requests[1].token.kind == kind);
    return requests;
  };
  const Reply pre_vote = protocol::VoteResponse{.term = 0, .granted = true, .previous_term = {}};
  const Reply vote = protocol::VoteResponse{.term = 1, .granted = true, .previous_term = {}};
  assert(!driver->Complete(40, take_both(RequestKind::kPreVote)[0].token, &pre_vote));
  assert(!driver->Complete(40, take_both(RequestKind::kVote)[0].token, &vote));
  const Reply success = protocol::AppendResponse{.term = 1, .success = true, .last_index = {}};
  for (const auto& request : take_both(RequestKind::kAppend)) {
    assert(!driver->Complete(40, request.token, &success));
  }

  LogPosition position;
  assert(!driver->Submit(41, 1, "one", position));
  const auto first = take_both(RequestKind::kAppend);
  assert(!driver->Complete(41, first[0].token, &success));
  assert(!driver->Submit(42, 1, "two", position));
  const auto second = take_both(RequestKind::kAppend);
  assert(!driver->Complete(42, second[0].token, &success));
  assert(driver->AppliedIndex() == position.index);
  assert(!driver->SaveSnapshot(43, [&](const SnapshotMetadata& metadata) {
    assert(metadata.position.index == position.index);
    return SnapshotPublication{.error = {}, .published = true};
  }));

  const auto heartbeat = [&](TimeMs now) {
    assert(!driver->Tick(now));
    const auto requests = driver->TakeRequests();
    assert(requests.size() == 1 && requests[0].token.peer == "b" && requests[0].token.kind == RequestKind::kAppend);
    assert(!driver->Complete(now, requests[0].token, &success));
  };
  heartbeat(52);
  assert(!driver->Complete(53, second[1].token, nullptr));
  heartbeat(62);
  assert(!driver->Complete(63, first[1].token, nullptr));

  assert(!driver->Tick(72));
  const auto requests = driver->TakeRequests();
  assert(requests.size() == 2 && requests[1].token.peer == "c" && requests[1].token.kind == RequestKind::kSnapshot);
  assert(std::get<protocol::SnapshotRequest>(requests[1].request).snapshot.position.index == position.index);
  assert(!driver->Complete(72, requests[0].token, &success));
  assert(!driver->Complete(72, first[1].token, &success));
  assert(!driver->Complete(72, second[1].token, &success));
  const Reply installed = protocol::SnapshotResponse{.term = 1, .success = true};
  assert(!driver->Complete(73, requests[1].token, &installed));
  assert(!driver->Submit(74, 1, "after snapshot", position));
  const auto after = take_both(RequestKind::kAppend);
  assert(std::get<protocol::AppendRequest>(after[1].request).header.previous.index + 1 == position.index);
}

void ReadWithinLeaderLease() {
  Disk leader_disk;
  Disk follower_disk;
  std::error_code ec;
  auto timing = kTiming;
  timing.voter_holdoff_ms = 50;
  timing.leader_lease_ms = 25;
  const auto apply = [](uint64_t, const LogEntry&) { return std::error_code{}; };
  const auto open_follower = [&](TimeMs now) {
    auto config = Config();
    config.local_peer = "b";
    return Driver::Open(std::move(config), timing, std::make_unique<MemoryStorage>(follower_disk), {}, now, apply, ec);
  };

  auto invalid = timing;
  invalid.leader_lease_ms = invalid.voter_holdoff_ms;
  assert(!Driver::Open(Config(), invalid, std::make_unique<MemoryStorage>(leader_disk), {}, 0, apply, ec));
  assert(ec == std::errc::invalid_argument);

  auto leader = Driver::Open(Config(), timing, std::make_unique<MemoryStorage>(leader_disk), {}, 0, apply, ec);
  auto follower = open_follower(0);
  assert(leader && follower && !ec);
  ElectWithFollower(*leader, *follower, 50);
  assert(leader->CheckReadLease(50, 1) == std::errc::resource_unavailable_try_again);
  ReplicateToFollower(*leader, *follower, 55, 65);
  assert(!leader->CheckReadLease(74, 1));
  assert(leader->CheckReadLease(75, 1) == std::errc::resource_unavailable_try_again);
  assert(leader->CheckReadLease(74, 1) == std::errc::invalid_argument);
  assert(!leader->Tick(75));
  ReplicateToFollower(*leader, *follower, 80, 91);
  assert(!leader->CheckReadLease(91, 1));
  assert(leader->CheckReadLease(90, 1) == std::errc::invalid_argument);

  assert(!leader->TransferLeadership(92, 1, "a"));
  for (const auto& target : {std::optional<std::string>{"b"}, std::optional<std::string>{}}) {
    assert(leader->TransferLeadership(92, 1, target) == std::errc::operation_not_supported);
    assert(!leader->TransferInProgress() && leader->TakeRequests().empty());
  }

  LogPosition position;
  assert(!leader->Submit(92, 1, "value", position));
  ReplicateToFollower(*leader, *follower, 92, 92);
  assert(leader->AppliedIndex() == position.index && follower_disk.term_vote.term == 1);

  follower.reset();
  follower = open_follower(92);
  assert(follower && !ec);
  protocol::VoteResponse vote;
  const protocol::VoteRequest newer{.route = {.group = "g", .from = "a", .to = "b"}, .term = 2, .last_log = position};
  assert(!follower->ReceiveVote(93, newer, false, vote) && !vote.granted && vote.rejected_by_lease == true);
  assert(!leader->ChangeVoters(94, 1, {"a", "b", "c"}));
  assert(leader->CheckReadLease(94, 1) == std::errc::operation_in_progress);
  assert(!leader->CancelVoterCatchup(95, 1));
  assert(!leader->CheckReadLease(99, 1));
  assert(!follower->ReceiveVote(141, newer, false, vote) && !vote.granted);
  assert(!follower->ReceiveVote(142, newer, false, vote) && vote.granted);
}

void ResumeAfterTransferRefusal() {
  Disk leader_disk;
  Disk follower_disk;
  std::error_code ec;
  const auto apply = [](uint64_t, const LogEntry&) { return std::error_code{}; };
  auto leader = Driver::Open(Config(), kTiming, std::make_unique<MemoryStorage>(leader_disk), {}, 0, apply, ec);
  assert(leader && !ec);

  auto config = Config();
  config.local_peer = "b";
  auto timing = kTiming;
  timing.voter_holdoff_ms = 40;
  auto follower =
      Driver::Open(std::move(config), timing, std::make_unique<MemoryStorage>(follower_disk), {}, 0, apply, ec);
  assert(follower && !ec);
  ElectWithFollower(*leader, *follower, 40);
  ReplicateToFollower(*leader, *follower, 41, 41);

  assert(!leader->TransferLeadership(42, 1, "b") && leader->TransferInProgress());
  const auto transfer = leader->TakeRequests();
  assert(transfer.size() == 1 && transfer.front().token.kind == RequestKind::kTransfer);

  LogPosition position;
  assert(leader->Submit(42, 1, "value", position) == std::errc::operation_in_progress);
  protocol::TransferResponse response;
  assert(!follower->ReceiveTransfer(43, std::get<protocol::TransferRequest>(transfer.front().request), response));
  assert(!response.accepted && response.term == 1 && follower->TakeRequests().empty());
  const Reply refused = response;
  assert(!leader->Complete(43, transfer.front().token, &refused));
  assert(!leader->TransferInProgress() && !leader->Submit(43, 1, "value", position));
  ReplicateToFollower(*leader, *follower, 44, 44);
  assert(leader->AppliedIndex() == position.index);
}

void WaitBeforeCampaigning() {
  auto timing = kTiming;
  timing.voter_holdoff_ms = 80;
  Disk disk;
  std::error_code ec;
  auto driver = Driver::Open(
      Config(), timing, std::make_unique<MemoryStorage>(disk), {}, 100,
      [](uint64_t, const LogEntry&) { return std::error_code{}; }, ec);
  assert(driver && !ec && driver->NextDeadline() == 180);
  assert(!driver->ScheduleCampaign(101, 20, 0, 5) && driver->NextDeadline() == 180);
  assert(!driver->Tick(179) && driver->TakeRequests().empty() && disk.term_vote.term == 0);
  assert(!driver->Tick(180));
  const auto sent = driver->TakeRequests();
  assert(sent.size() == 1 && sent.front().token.kind == RequestKind::kPreVote);
}

void HoldVotesAfterLeaderContact() {
  const protocol::Route route{.group = "g", .from = "b", .to = "a"};
  auto timing = kTiming;
  timing.voter_holdoff_ms = 80;
  Disk disk;
  std::error_code ec;
  auto driver = Driver::Open(
      Config(), timing, std::make_unique<MemoryStorage>(disk), {}, 0,
      [](uint64_t, const LogEntry&) { return std::error_code{}; }, ec);
  assert(driver && !ec);

  protocol::AppendResponse append_reply;
  assert(!driver->ReceiveAppend(65, {.route = route, .term = 2, .previous = {}, .leader_commit = 0}, {}, append_reply));
  assert(append_reply.success && driver->NextDeadline() == 145);
  assert(!driver->ReceiveAppend(70, {.route = route, .term = 1, .previous = {}, .leader_commit = 0}, {}, append_reply));
  assert(!append_reply.success && driver->NextDeadline() == 145);

  protocol::VoteResponse vote;
  assert(!driver->ReceiveVote(90, {.route = route, .term = 1, .last_log = {}}, true, vote));
  assert(!vote.granted && vote.rejected_by_lease == false);
  for (auto pre_vote : {true, false}) {
    assert(!driver->ReceiveVote(91, {.route = route, .term = 3, .last_log = {}}, pre_vote, vote));
    assert(!vote.granted && vote.rejected_by_lease == true && vote.term == 2);
  }
  assert(disk.term_vote.term == 2 && !disk.term_vote.voted_for);

  protocol::TransferResponse transfer;
  assert(!driver->ReceiveTransfer(144, {.route = route, .term = 2}, transfer) && !transfer.accepted);
  assert(!driver->ReceiveTransfer(145, {.route = route, .term = 2}, transfer) && transfer.accepted);
  assert(disk.term_vote.term == 3 && disk.term_vote.voted_for == "a");
}

void HoldVotesAfterSnapshotAndReopen() {
  const protocol::Route route{.group = "g", .from = "b", .to = "a"};
  auto timing = kTiming;
  timing.voter_holdoff_ms = 80;
  Disk disk;
  disk.term_vote = {.term = 1, .voted_for = "b"};
  std::error_code ec;
  const auto open = [&](TimeMs now) {
    return Driver::Open(
        Config(), timing, std::make_unique<MemoryStorage>(disk), {}, now,
        [](uint64_t, const LogEntry&) { return std::error_code{}; }, ec);
  };
  auto driver = open(0);
  assert(driver && !ec);
  const protocol::VoteRequest vote{.route = route, .term = 2, .last_log = {}};
  protocol::VoteResponse response;
  assert(!driver->ReceiveVote(79, vote, false, response) && !response.granted);
  assert(disk.term_vote.term == 1 && disk.term_vote.voted_for == "b");

  SnapshotAdmission admission;
  const protocol::SnapshotRequest snapshot{
      .route = route, .term = 1, .snapshot = {.position = {.term = 1, .index = 1}, .voters = Config().initial_voters}};
  assert(!driver->BeginSnapshotInstall(85, snapshot, [] { return std::error_code{}; }, admission));
  assert(driver->NextDeadline() == 165);
  protocol::SnapshotResponse installed;
  assert(!driver->CompleteSnapshotInstall(90, std::get<uint64_t>(admission), nullptr, installed));
  assert(!installed.success);
  assert(!driver->ReceiveVote(164, vote, false, response) && !response.granted);

  driver.reset();
  driver = open(10);
  assert(driver && !ec && driver->NextDeadline() == 90);
  assert(!driver->ReceiveVote(89, vote, false, response) && !response.granted && response.rejected_by_lease == true);
  assert(disk.term_vote.term == 1 && disk.term_vote.voted_for == "b");
  assert(!driver->ReceiveVote(90, vote, false, response) && response.granted && !response.rejected_by_lease);
  assert(disk.term_vote.term == 2 && disk.term_vote.voted_for == "b");
}

void RecoverAfterVoteWriteFailure(bool vote_survives) {
  Disk disk;
  std::error_code ec;
  const auto open = [&](TimeMs now) {
    return Driver::Open(
        Config({"a", "b", "c"}), kTiming, std::make_unique<MemoryStorage>(disk), {}, now,
        [](uint64_t, const LogEntry&) { return std::error_code{}; }, ec);
  };

  auto driver = open(0);
  assert(driver && !ec);
  disk.fail_vote = !vote_survives;
  disk.fail_vote_sync = vote_survives;

  const protocol::VoteRequest vote_b{.route = {.group = "g", .from = "b", .to = "a"}, .term = 1, .last_log = {}};
  protocol::VoteResponse reply{.term = 99, .granted = false, .previous_term = {}};
  assert(driver->ReceiveVote(1, vote_b, false, reply) == std::errc::io_error);
  assert(reply.term == 99 && !reply.granted);
  assert(disk.term_vote.term == (vote_survives ? 1 : 0));
  assert(driver->Tick(2) == std::errc::io_error && driver->TakeRequests().empty());
  driver.reset();

  disk.fail_vote = false;
  disk.fail_vote_sync = false;
  driver = open(3);
  assert(driver && !ec);

  auto vote_c = vote_b;
  vote_c.route.from = "c";
  assert(!driver->ReceiveVote(4, vote_c, false, reply));
  assert(reply.term == 1 && reply.granted == !vote_survives);
  assert(!driver->ReceiveVote(5, vote_b, false, reply));
  assert(reply.term == 1 && reply.granted == vote_survives);
}

void RecoverAfterSelfVoteWriteFailure(bool vote_survives) {
  const std::vector<std::string> old_voters{"a", "b", "c"};
  const VoterConfiguration joint{.peers = {"a", "d", "e"}, .old_peers = old_voters};
  Disk disk;
  disk.term_vote = {.term = 1, .voted_for = "b"};
  disk.log = {{.term = 1, .kind = EntryKind::kConfiguration, .data = {}, .voters = joint}};
  unsigned applied = 0;
  std::error_code ec;
  const auto open = [&](TimeMs now) {
    auto driver = Driver::Open(
        Config(old_voters), kTiming, std::make_unique<MemoryStorage>(disk), {}, now,
        [&](uint64_t, const LogEntry&) {
          ++applied;
          return std::error_code{};
        },
        ec);
    ReplicaView view;
    assert(driver && !ec && !driver->GetView(view) && view.role == Role::kFollower);
    assert(view.voters.peers == joint.peers && view.voters.old_peers == joint.old_peers &&
           view.configuration_index == 1);
    return driver;
  };

  auto driver = open(0);
  const auto pre_vote = [&](TimeMs now) {
    assert(!driver->Tick(now));
    const auto requests = driver->TakeRequests();
    assert(requests.size() == 4);
    const Reply granted = protocol::VoteResponse{.term = disk.term_vote.term, .granted = true, .previous_term = {}};
    const auto vote = [&](std::string_view peer) {
      const auto it =
          std::ranges::find(requests, peer, [](const auto& request) { return std::string_view(request.token.peer); });
      assert(it != requests.end() && it->token.kind == RequestKind::kPreVote);
      const auto& request = std::get<protocol::VoteRequest>(it->request);
      assert(request.term == disk.term_vote.term + 1 && request.last_log.index == 1 && request.last_log.term == 1);
      return driver->Complete(now, it->token, &granted);
    };

    assert(!vote("b") && driver->TakeRequests().empty());
    return vote("d");
  };

  disk.fail_vote = !vote_survives;
  disk.fail_vote_sync = vote_survives;
  assert(pre_vote(40) == std::errc::io_error);
  assert(disk.term_vote.term == (vote_survives ? 2 : 1));
  assert(disk.term_vote.voted_for == (vote_survives ? "a" : "b"));
  assert(driver->Tick(41) == std::errc::io_error && driver->TakeRequests().empty());
  assert(disk.log.size() == 1 && applied == 0);
  driver.reset();

  disk.fail_vote = false;
  disk.fail_vote_sync = false;
  driver = open(42);
  const auto retry_term = disk.term_vote.term + 1;
  assert(!pre_vote(82));
  assert(disk.term_vote.term == retry_term && disk.term_vote.voted_for == "a");
  const auto requests = driver->TakeRequests();
  assert(requests.size() == 4);
  for (const auto& request : requests) {
    assert(request.token.kind == RequestKind::kVote && request.token.term == retry_term);
  }
  ReplicaView view;
  assert(!driver->GetView(view) && view.role == Role::kCandidate && !view.leader_ready);
  assert(disk.log.size() == 1 && applied == 0);
}

void RecoverAfterFollowerWriteFailure(bool record_survives) {
  Disk disk;
  auto applied = 0;
  const auto apply = [&](uint64_t index, const LogEntry& entry) {
    assert(index == 1 && entry.data == "x");
    ++applied;
    return std::error_code{};
  };
  std::error_code ec;
  disk.term_vote = {.term = 1, .voted_for = "b"};
  auto driver = Driver::Open(Config(), kTiming, std::make_unique<MemoryStorage>(disk), {}, 0, apply, ec);
  assert(driver && !ec);

  const protocol::AppendHeader append{
      .route = {.group = "g", .from = "b", .to = "a"}, .term = 2, .previous = {}, .leader_commit = 1};
  const LogEntryView entry{.term = 2, .kind = EntryKind::kData, .data = "x"};
  protocol::AppendResponse reply{.term = 99, .success = true, .last_index = {}};
  disk.fail_suffix = !record_survives;
  disk.fail_suffix_sync = record_survives;
  assert(driver->ReceiveAppend(5, append, std::span{&entry, 1}, reply) == std::errc::io_error);
  assert(reply.term == 99 && disk.term_vote.term == 2 && !disk.term_vote.voted_for && applied == 0);
  assert(disk.log.size() == (record_survives ? 1 : 0));
  assert(driver->Tick(6) == std::errc::io_error && driver->TakeRequests().empty());
  driver.reset();

  disk.fail_suffix = false;
  disk.fail_suffix_sync = false;
  driver = Driver::Open(Config(), kTiming, std::make_unique<MemoryStorage>(disk), {}, 7, apply, ec);
  assert(driver && !ec && applied == 0);

  // The term survived, but success depends on the log found at reopen.
  auto heartbeat = append;
  heartbeat.previous = {.term = 2, .index = 1};
  assert(!driver->ReceiveAppend(8, heartbeat, {}, reply));
  assert(reply.success == record_survives && reply.term == 2);
  assert(applied == (record_survives ? 1 : 0));

  assert(!driver->ReceiveAppend(9, append, std::span{&entry, 1}, reply));
  assert(reply.success && reply.term == 2 && applied == 1 && driver->AppliedIndex() == 1);
}

void RecoverAfterPartialFollowerRepair(std::size_t written) {
  Disk disk;
  disk.term_vote.term = 2;
  disk.log = {{.term = 1, .kind = EntryKind::kData, .data = "committed", .voters = {}},
              {.term = 1, .kind = EntryKind::kData, .data = "old", .voters = {}}};

  std::vector<std::string> applied;
  const auto apply = [&](uint64_t index, const LogEntry& entry) {
    assert(index == applied.size() + 1);
    applied.push_back(entry.data);
    return std::error_code{};
  };
  std::error_code ec;
  const auto open = [&](TimeMs now) {
    return Driver::Open(Config(), kTiming, std::make_unique<MemoryStorage>(disk), {}, now, apply, ec);
  };
  auto driver = open(0);
  assert(driver && !ec);

  protocol::AppendHeader append{.route = {.group = "g", .from = "b", .to = "a"},
                                .term = 2,
                                .previous = {.term = 1, .index = 1},
                                .leader_commit = 1};
  protocol::AppendResponse reply{};
  assert(!driver->ReceiveAppend(1, append, {}, reply) && reply.success);
  assert(applied == std::vector<std::string>{"committed"});

  constexpr LogEntryView replacement[] = {{.term = 2, .kind = EntryKind::kData, .data = "new"},
                                          {.term = 2, .kind = EntryKind::kData, .data = "next"}};
  append.leader_commit = 3;
  disk.fail_suffix_after = written;
  reply = {.term = 99, .success = false, .last_index = 0};
  assert(driver->ReceiveAppend(2, append, replacement, reply) == std::errc::io_error);
  assert(reply.term == 99 && !reply.success && applied.size() == 1);
  assert(disk.log.size() == written + 1 && disk.log.front().data == "committed");
  assert(driver->Tick(3) == std::errc::io_error && driver->TakeRequests().empty());
  driver.reset();

  disk.fail_suffix_after.reset();
  applied.clear();
  driver = open(4);
  assert(driver && !ec && applied.empty());
  assert(!driver->ReceiveAppend(5, append, replacement, reply) && reply.success);
  assert((applied == std::vector<std::string>{"committed", "new", "next"}));
}

void RecoverVotersAfterInterruptedFinalAppend(bool final_survives) {
  const VoterConfiguration joint{.peers = {"d", "e", "f"}, .old_peers = {"a", "b", "c"}};
  Disk disk;
  disk.term_vote.term = 1;
  disk.log = {{.term = 1, .kind = EntryKind::kNoOp, .data = {}, .voters = {}},
              {.term = 1, .kind = EntryKind::kConfiguration, .data = {}, .voters = joint},
              {.term = 1, .kind = EntryKind::kNoOp, .data = {}, .voters = {}}};

  std::error_code ec;
  std::vector<uint64_t> applied;
  const auto open = [&](TimeMs now) {
    return Driver::Open(
        Config({"a", "b", "c"}), kTiming, std::make_unique<MemoryStorage>(disk), {}, now,
        [&](uint64_t index, const LogEntry&) {
          applied.push_back(index);
          return std::error_code{};
        },
        ec);
  };
  auto driver = open(0);
  assert(driver && !ec);

  const protocol::AppendHeader append{.route = {.group = "g", .from = "d", .to = "a"},
                                      .term = 2,
                                      .previous = {.term = 1, .index = 2},
                                      .leader_commit = 4};
  const LogEntryView entries[] = {{.term = 2, .kind = EntryKind::kNoOp},
                                  {.term = 2, .kind = EntryKind::kConfiguration, .voters = joint.peers}};
  disk.fail_suffix_after = final_survives ? 2 : 1;
  protocol::AppendResponse reply{.term = 99, .success = false, .last_index = 0};
  assert(driver->ReceiveAppend(1, append, entries, reply) == std::errc::io_error);
  assert(reply.term == 99 && !reply.success && applied.empty());
  assert(driver->Tick(2) == std::errc::io_error && driver->TakeRequests().empty());
  driver.reset();

  disk.fail_suffix_after.reset();
  driver = open(3);
  assert(driver && !ec && applied.empty());
  ReplicaView view;
  assert(!driver->GetView(view));
  assert(view.voters.peers == joint.peers && view.configuration_index == (final_survives ? 4 : 2));
  assert(view.voters.old_peers == (final_survives ? std::vector<std::string>{} : joint.old_peers));

  assert(!driver->ReceiveAppend(4, append, entries, reply) && reply.success);
  assert(!driver->GetView(view) && view.configuration_index == 4 && !view.changing_voters);
  assert(view.voters.peers == joint.peers && view.voters.old_peers.empty());
  assert((applied == std::vector<uint64_t>{1, 2, 3, 4}));
}

void CompleteFollowerWriteOffThread() {
  Disk disk;
  disk.term_vote = {.term = 1, .voted_for = "b"};
  disk.fail_suffix_after = 1;
  std::vector<std::string> applied;
  const auto apply = [&](uint64_t index, const LogEntry& entry) {
    assert(index == applied.size() + 1);
    applied.push_back(entry.data);
    return std::error_code{};
  };

  std::error_code ec;
  const auto open = [&](TimeMs now) {
    return Driver::Open(Config(), kTiming, std::make_unique<MemoryStorage>(disk), {}, now, apply, ec);
  };
  auto driver = open(0);
  assert(driver && !ec);

  const protocol::AppendRequest request{
      .header = {.route = {.group = "g", .from = "b", .to = "a"}, .term = 2, .previous = {}, .leader_commit = 2},
      .entries = {{.term = 2, .kind = EntryKind::kData, .data = "first", .voters = {}},
                  {.term = 2, .kind = EntryKind::kData, .data = "second", .voters = {}}}};
  AppendWrite write;
  assert(!driver->PrepareAppend(1, request, write));
  assert(disk.term_vote.term == 1 && disk.log.empty() && applied.empty());

  std::promise<void> entered;
  std::promise<void> resume;
  auto resumed = resume.get_future();
  disk.before_replace = [&] {
    assert(disk.term_vote.term == 2 && !disk.term_vote.voted_for);
    entered.set_value();
    resumed.wait();
  };
  auto io = std::async(std::launch::async, [job = std::move(write)]() mutable { return std::move(job).Run(); });
  entered.get_future().wait();
  const auto pending = std::errc::operation_in_progress;
  protocol::AppendResponse reply{.term = 99, .success = false, .last_index = 0};
  std::optional<AppliedData> data;
  assert(driver->Tick(400) == pending && driver->TakeRequests().empty() && !driver->NextDeadline());
  assert(driver->PrepareAppend(400, request, write) == pending);
  assert(driver->ReceiveAppend(400, request.header, {}, reply) == pending);
  assert(driver->ReadAppliedData(1, data) == pending && driver->SetReadOnly(true) == pending);
  assert(driver->CheckReadBarrier({}) == pending);
  assert(applied.empty() && reply.term == 99);
  resume.set_value();
  const auto failed = io.get();

  assert(driver->Tick(400) == pending && applied.empty());
  assert(driver->CompleteAppend(2, failed, reply) == std::errc::io_error);
  assert(reply.term == 99 && applied.empty() && disk.log.size() == 1 && disk.log.front().data == "first");
  assert(driver->Tick(3) == std::errc::io_error);
  driver.reset();

  disk.before_replace = {};
  disk.fail_suffix_after.reset();
  driver = open(4);
  assert(driver && !ec && !driver->PrepareAppend(5, request, write));
  assert(driver->CompleteAppend(400, failed, reply) == std::errc::invalid_argument);
  const auto done = std::move(write).Run();
  assert(disk.log.size() == 2 && applied.empty());
  assert(!driver->CompleteAppend(6, done, reply) && reply.success && reply.last_index == 2);
  assert((applied == std::vector<std::string>{"first", "second"}));
  assert(driver->CompleteAppend(7, done, reply) == std::errc::invalid_argument);

  auto canceled = request;
  canceled.header.term = 3;
  assert(!driver->PrepareAppend(7, std::move(canceled), write));
  const auto canceled_io = std::move(write).Cancel();
  assert(driver->CompleteAppend(8, canceled_io, reply) == std::errc::operation_canceled);
  assert(disk.term_vote.term == 2 && applied.size() == 2 && reply.term == 2);
}

void ReopenAfterFollowerApplyFailure(bool defer_write) {
  Disk disk;
  const auto error = std::make_error_code(std::errc::io_error);
  std::vector<std::string> applied;
  bool fail_apply = true;
  const auto apply = [&](uint64_t index, const LogEntry& entry) {
    assert(disk.log.size() == 2 && index == applied.size() + 1);
    if (index == 2 && fail_apply) {
      return error;
    }

    applied.push_back(entry.data);
    return std::error_code{};
  };
  std::error_code ec;
  const auto open = [&](TimeMs now) {
    return Driver::Open(Config(), kTiming, std::make_unique<MemoryStorage>(disk), {}, now, apply, ec);
  };
  auto driver = open(0);
  assert(driver && !ec);

  const protocol::AppendRequest request{
      .header = {.route = {.group = "g", .from = "b", .to = "a"}, .term = 2, .previous = {}, .leader_commit = 2},
      .entries = {{.term = 2, .kind = EntryKind::kData, .data = "first", .voters = {}},
                  {.term = 2, .kind = EntryKind::kData, .data = "second", .voters = {}}}};
  protocol::AppendResponse reply{.term = 99, .success = false, .last_index = 87};
  if (defer_write) {
    AppendWrite write;
    assert(!driver->PrepareAppend(1, request, write));
    const auto written = std::move(write).Run();
    assert(disk.log.size() == 2 && applied.empty());
    assert(driver->CompleteAppend(2, written, reply) == error);
  } else {
    std::vector<LogEntryView> entries;
    for (const auto& entry : request.entries) {
      entries.push_back({.term = entry.term, .kind = entry.kind, .data = entry.data});
    }

    assert(driver->ReceiveAppend(2, request.header, entries, reply) == error);
  }

  assert(reply.term == 99 && !reply.success && reply.last_index == 87);
  assert(applied == std::vector<std::string>{"first"} && driver->AppliedIndex() == 1);
  std::optional<AppliedData> data;
  assert(driver->ReadAppliedData(1, data) == error && !data);
  auto heartbeat = request.header;
  heartbeat.previous = {.term = 2, .index = 2};
  assert(driver->ReceiveAppend(3, heartbeat, {}, reply) == error);
  assert(driver->Tick(4) == error && driver->TakeRequests().empty());
  driver.reset();

  fail_apply = false;
  applied.clear();
  driver = open(5);
  assert(driver && !ec && driver->AppliedIndex() == 0 && applied.empty());
  assert(!driver->ReceiveAppend(6, heartbeat, {}, reply));
  assert(reply.success && reply.term == 2 && reply.last_index == 2);
  assert((applied == std::vector<std::string>{"first", "second"}) && driver->AppliedIndex() == 2);
}

void PinStoreWhileWriting() {
  Disk disk;
  bool closed = false;
  disk.on_close = [&] { closed = true; };
  std::promise<void> entered;
  std::promise<void> resume;
  auto resumed = resume.get_future();
  disk.before_replace = [&] {
    entered.set_value();
    resumed.wait();
  };

  std::error_code ec;
  auto driver = Driver::Open(
      Config(), kTiming, std::make_unique<MemoryStorage>(disk), {}, 0,
      [](uint64_t, const LogEntry&) { return std::error_code{}; }, ec);
  assert(driver && !ec);

  AppendWrite write;
  assert(!driver->PrepareAppend(
      1,
      {.header = {.route = {.group = "g", .from = "b", .to = "a"}, .term = 1, .previous = {}, .leader_commit = 0},
       .entries = {{.term = 1, .kind = EntryKind::kNoOp, .data = {}, .voters = {}}}},
      write));
  auto io = std::async(std::launch::async, [job = std::move(write)]() mutable { return std::move(job).Run(); });
  entered.get_future().wait();
  driver.reset();
  assert(!closed);
  resume.set_value();
  (void)io.get();
  assert(closed && disk.log.size() == 1);
}

void BatchDataToTarget() {
  Disk disk;
  auto options = kTiming;
  options.max_bytes_per_append = 10;
  options.append_bytes_target = 4;
  std::error_code ec;
  auto driver = Driver::Open(
      Config({"a"}), options, std::make_unique<MemoryStorage>(disk), {}, 0,
      [](uint64_t, const LogEntry&) { return std::error_code{}; }, ec);
  assert(driver && !ec && !driver->Tick(40));

  LogPosition position;
  for (const auto payload : {"abc", "def", "large", "tail"}) {
    assert(!driver->Submit(41, 1, payload, position));
  }

  assert(!driver->ChangeVoters(42, 1, {"a", "b"}));
  const auto reply = [&](TimeMs now, bool matched, std::vector<std::string> expected) {
    const auto sent = driver->TakeRequests();
    assert(sent.size() == 1 && sent.front().token.kind == RequestKind::kAppend);
    const auto& batch = std::get<protocol::AppendRequest>(sent.front().request);
    std::vector<std::string> data;
    for (const auto& entry : batch.entries) {
      if (entry.kind == EntryKind::kData) {
        data.push_back(entry.data);
      }
    }

    assert(data == expected);
    const Reply response = protocol::AppendResponse{.term = 1, .success = matched, .last_index = {0}};
    assert(!driver->Complete(now, sent.front().token, &response));
  };

  reply(42, false, {});
  assert(!driver->Tick(52));
  reply(52, true, {"abc", "def"});
  assert(!driver->Tick(62));
  reply(62, true, {"large"});
  assert(!driver->Tick(72));
  reply(72, true, {"tail"});
}

void RejectOversizedProposal() {
  Disk disk;
  auto options = kTiming;
  options.max_bytes_per_append = 4;
  std::error_code ec;
  std::vector<std::string> applied;
  auto driver = Driver::Open(
      Config({"a"}), options, std::make_unique<MemoryStorage>(disk), {}, 0,
      [&](uint64_t, const LogEntry& entry) {
        if (entry.kind == EntryKind::kData) {
          applied.push_back(entry.data);
        }

        return std::error_code{};
      },
      ec);
  assert(driver && !ec && !driver->Tick(40));

  ReplicaView view;
  assert(!driver->GetView(view) && view.leader_ready && view.applied == 1);
  LogPosition position{};
  bool appended = false;
  assert(driver->Submit(41, view.term, "large", position, [&](auto) { appended = true; }) == std::errc::message_size);
  assert(!appended && position.index == 0 && applied.empty() && disk.log.size() == 1);
  assert(!driver->Submit(42, view.term, "fits", position, [&](auto) { appended = true; }));
  assert(appended && position.index == 2 && applied == std::vector<std::string>{"fits"});
}

void CheckVoterChangeBudget() {
  Disk disk;
  auto options = kTiming;
  options.max_bytes_per_append = 3;
  std::error_code ec;
  auto driver = Driver::Open(
      Config({"a"}), options, std::make_unique<MemoryStorage>(disk), {}, 0,
      [](uint64_t, const LogEntry&) { return std::error_code{}; }, ec);
  assert(driver && !ec && !driver->Tick(40));

  ReplicaView view;
  assert(driver->ChangeVoters(41, 1, {"a", "bc"}) == std::errc::message_size);
  assert(!driver->GetView(view) && view.leader_ready && !view.changing_voters);
  assert(view.configuration_index == 0 && view.replication.empty());
  assert(disk.log.size() == 1 && driver->TakeRequests().empty());

  LogPosition position;
  assert(!driver->Submit(42, 1, "yes", position) && position.index == 2);

  disk.reject_final_configuration = true;
  assert(driver->ChangeVoters(43, 1, {"a", "b"}) == std::errc::invalid_argument);
  assert(!driver->GetView(view) && !view.changing_voters && view.replication.empty());
  assert(disk.log.size() == 2 && driver->TakeRequests().empty());
  disk.reject_final_configuration = false;

  assert(!driver->ChangeVoters(44, 1, {"a", "b"}));
  const auto reply = [&](TimeMs now, bool success, uint64_t last) {
    const auto requests = driver->TakeRequests();
    assert(requests.size() == 1 && requests.front().token.peer == "b");
    const auto& append = std::get<protocol::AppendRequest>(requests.front().request);
    if (success) {
      assert(append.header.previous.index + append.entries.size() == last);
    }

    const Reply response = protocol::AppendResponse{.term = 1, .success = success, .last_index = last};
    assert(!driver->Complete(now, requests.front().token, &response));
  };
  reply(44, false, 0);
  assert(!driver->Tick(54));
  reply(54, true, 2);
  assert(disk.log.size() == 3 && disk.log.back().voters.old_peers == std::vector<std::string>{"a"});
  assert(!driver->Tick(64));
  reply(64, true, 3);
  assert(disk.log.size() == 4 && disk.log.back().voters.old_peers.empty());
  assert(!driver->Tick(74));
  reply(74, true, 4);
  assert(!driver->GetView(view) && view.applied == 4 && !view.changing_voters);
  assert((view.voters.peers == std::vector<std::string>{"a", "b"}));
}

void RecoverAfterMembershipWriteFailure(bool final_entry, bool record_survives) {
  Disk disk;
  std::error_code ec;
  std::vector<uint64_t> applied;
  const auto open = [&](TimeMs now) {
    return Driver::Open(
        Config({"a"}), kTiming, std::make_unique<MemoryStorage>(disk), {}, now,
        [&](uint64_t index, const LogEntry&) {
          applied.push_back(index);
          return std::error_code{};
        },
        ec);
  };
  auto driver = open(0);
  assert(driver && !ec && !driver->Tick(40));
  assert(!driver->ChangeVoters(41, 1, {"b"}));
  const auto reply = [&](TimeMs now, bool success, uint64_t last) {
    const auto requests = driver->TakeRequests();
    assert(requests.size() == 1 && requests.front().token.peer == "b");
    const auto& append = std::get<protocol::AppendRequest>(requests.front().request);
    if (success) {
      assert(append.header.previous.index + append.entries.size() == last);
    }

    const Reply response = protocol::AppendResponse{.term = 1, .success = success, .last_index = last};
    return driver->Complete(now, requests.front().token, &response);
  };

  assert(!reply(41, false, 0) && !driver->Tick(51));
  if (final_entry) {
    assert(!reply(51, true, 1));
    assert(disk.log.size() == 2 && !driver->Tick(61));
  }

  disk.fail_suffix = !record_survives;
  disk.fail_suffix_sync = record_survives;
  const TimeMs now = final_entry ? 61 : 51;
  assert(reply(now, true, final_entry ? 2 : 1) == std::errc::io_error);
  assert(driver->Tick(now + 1) == std::errc::io_error && driver->TakeRequests().empty());
  assert(applied == std::vector<uint64_t>{1});
  driver.reset();

  disk.fail_suffix = false;
  disk.fail_suffix_sync = false;
  applied.clear();
  driver = open(now + 2);
  assert(driver && !ec && applied.empty());

  ReplicaView view;
  assert(!driver->GetView(view) && view.role == Role::kFollower);
  const bool has_joint = final_entry || record_survives;
  const bool has_final = final_entry && record_survives;
  const uint64_t last = has_final ? 3 : has_joint ? 2 : 1;
  assert(view.last_log.index == last && disk.log.size() == last);
  assert(view.configuration_index == (has_joint ? last : 0));
  assert(view.voters.peers == std::vector<std::string>{has_joint ? "b" : "a"});
  assert(view.voters.old_peers ==
         (has_joint && !has_final ? std::vector<std::string>{"a"} : std::vector<std::string>{}));
}

void RecoverAfterProposalWriteFailure(bool record_survives) {
  Disk disk;
  std::error_code ec;
  std::vector<std::string> applied;
  const auto apply = [&](uint64_t, const LogEntry& entry) {
    if (entry.kind == EntryKind::kData) {
      applied.push_back(entry.data);
    }

    return std::error_code{};
  };
  auto open = [&](TimeMs now) {
    return Driver::Open(Config({"a"}), kTiming, std::make_unique<MemoryStorage>(disk), {}, now, apply, ec);
  };

  auto driver = open(0);
  assert(driver && !ec && !driver->Tick(40));
  disk.fail_suffix = !record_survives;
  disk.fail_suffix_sync = record_survives;

  LogPosition position{};
  bool appended = false;
  assert(driver->Submit(41, 1, "uncertain", position, [&](auto) { appended = true; }) == std::errc::io_error);
  assert(!appended && position.index == 0 && applied.empty());
  assert(driver->Tick(42) == std::errc::io_error && driver->TakeRequests().empty());
  assert(disk.log.size() == (record_survives ? 2 : 1));
  driver.reset();

  disk.fail_suffix = false;
  disk.fail_suffix_sync = false;
  driver = open(43);
  assert(driver && !ec && applied.empty());
  assert(!driver->Tick(83) && disk.term_vote.term == 2);
  const auto recovered = record_survives ? std::vector<std::string>{"uncertain"} : std::vector<std::string>{};
  assert(applied == recovered);

  assert(!driver->Submit(84, 2, "next", position));
  assert(applied.size() == recovered.size() + 1 && applied.back() == "next");
}

void AppendedBeforeApplyFailure() {
  Disk disk;
  bool appended = false;
  std::error_code ec;
  auto driver = Driver::Open(
      Config({"a"}), kTiming, std::make_unique<MemoryStorage>(disk), {}, 0,
      [&](uint64_t index, const LogEntry& entry) {
        if (entry.kind == EntryKind::kNoOp) {
          return std::error_code{};
        }

        assert(appended && index == 2 && entry.data == "fail");
        return std::make_error_code(std::errc::io_error);
      },
      ec);
  assert(driver && !ec && !driver->Tick(40));
  ReplicaView view;
  assert(!driver->GetView(view) && view.role == Role::kLeader && view.leader_ready && view.applied == 1);

  LogPosition position;
  const auto result = driver->Submit(41, view.term, "fail", position, [&](LogPosition stored) {
    assert(stored.index == 2 && disk.log.size() == 2 && disk.log.back().data == "fail");
    appended = true;
  });
  assert(result == std::errc::io_error && appended);
  assert(driver->AppliedIndex() == 1 && driver->GetView(view) == result && driver->TakeRequests().empty());

  std::optional<AppliedData> applied;
  assert(driver->ReadAppliedData(2, applied) == result);
}

}  // namespace
}  // namespace quorumkit

int main() {
  quorumkit::RestoreBeforeTraffic();
  quorumkit::RejectUnreadableConfiguration();
  quorumkit::ObserveFollowingBeforeApply();
  quorumkit::ChangeElectionTiming();
  quorumkit::CatchupUsesElectionTimeout();
  quorumkit::EndCatchupOnStepdown(false);
  quorumkit::EndCatchupOnStepdown(true);
  quorumkit::RenewCatchupWhileLearnersRespond(true);
  quorumkit::RenewCatchupWhileLearnersRespond(false);
  quorumkit::ScheduleCampaignDuringHeartbeats();
  quorumkit::WaitForReadBarrier();
  quorumkit::WaitForReadQuorum();
  quorumkit::ReadAppliedData();
  quorumkit::WaitForLearnerMatch(0);
  quorumkit::WaitForLearnerMatch(1);
  quorumkit::ReadOnlyFollowers();
  quorumkit::CheckQuorumAfterSlowSnapshot(0, true);
  quorumkit::CheckQuorumAfterSlowSnapshot(0, false);
  quorumkit::CheckQuorumAfterSlowSnapshot(55, true);
  quorumkit::CheckQuorumAfterSlowSnapshot(55, false);
  quorumkit::BacktrackAppend(quorumkit::ConflictReply::kHint, true);
  quorumkit::BacktrackAppend(quorumkit::ConflictReply::kHint, false);
  quorumkit::BacktrackAppend(quorumkit::ConflictReply::kNoHint, true);
  quorumkit::BacktrackAppend(quorumkit::ConflictReply::kOutOfRange, true);
  quorumkit::IgnorePreVoteFromClosedDriver();
  quorumkit::ConsumeElectionReplyTickets();
  quorumkit::IgnoreAppendReplyFromClosedDriver();
  quorumkit::IgnoreSnapshotDownloadFromClosedDriver();
  quorumkit::ReopenAfterSecondSnapshotLoadFailure();
  quorumkit::RejectReadQuorumFromAnotherDriver();
  quorumkit::ReportReplicationErrors();
  quorumkit::CountOnlyTheSentAppendPrefix();
  quorumkit::CompleteOverlappingAppends(3, 0);
  quorumkit::CompleteOverlappingAppends(4, 3);
  quorumkit::DrainAppendsBeforeSnapshotFallback();
  quorumkit::CaptureUpdatesSnapshotPosition();
  quorumkit::ReadWithinLeaderLease();
  quorumkit::ResumeAfterTransferRefusal();
  quorumkit::WaitBeforeCampaigning();
  quorumkit::HoldVotesAfterLeaderContact();
  quorumkit::HoldVotesAfterSnapshotAndReopen();
  quorumkit::RecoverAfterVoteWriteFailure(false);
  quorumkit::RecoverAfterVoteWriteFailure(true);
  quorumkit::RecoverAfterSelfVoteWriteFailure(false);
  quorumkit::RecoverAfterSelfVoteWriteFailure(true);
  quorumkit::RecoverAfterFollowerWriteFailure(false);
  quorumkit::RecoverAfterFollowerWriteFailure(true);
  quorumkit::RecoverAfterPartialFollowerRepair(0);
  quorumkit::RecoverAfterPartialFollowerRepair(1);
  quorumkit::RecoverVotersAfterInterruptedFinalAppend(false);
  quorumkit::RecoverVotersAfterInterruptedFinalAppend(true);
  quorumkit::CompleteFollowerWriteOffThread();
  quorumkit::ReopenAfterFollowerApplyFailure(false);
  quorumkit::ReopenAfterFollowerApplyFailure(true);
  quorumkit::PinStoreWhileWriting();
  quorumkit::BatchDataToTarget();
  quorumkit::RejectOversizedProposal();
  quorumkit::CheckVoterChangeBudget();
  for (const bool final_entry : {false, true}) {
    quorumkit::RecoverAfterMembershipWriteFailure(final_entry, false);
    quorumkit::RecoverAfterMembershipWriteFailure(final_entry, true);
  }
  quorumkit::RecoverAfterProposalWriteFailure(false);
  quorumkit::RecoverAfterProposalWriteFailure(true);
  quorumkit::AppendedBeforeApplyFailure();
}
