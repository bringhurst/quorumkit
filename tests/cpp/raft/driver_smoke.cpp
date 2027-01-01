#include <array>

#include "driver_fixture.hpp"

namespace quorumkit::raft::test {
namespace {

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

// The owner wakes with B's acknowledgment and an overdue timer. A can
// commit the correction and still step down in the same millisecond.
void DelayedQuorumCheck(TimeMs age) {
  Disk a, b;
  auto timing = kTiming;
  timing.election_timeout_ms = 1000;
  timing.heartbeat_ms = 50;
  const auto apply = [](uint64_t, const LogEntry&) { return std::error_code{}; };
  std::error_code ec;
  auto leader = Driver::Open(Config(), timing, std::make_unique<MemoryStorage>(a), {}, 0, apply, ec);
  auto config = Config();
  config.local_peer = "b";
  auto voter = Driver::Open(config, timing, std::make_unique<MemoryStorage>(b), {}, 0, apply, ec);
  assert(leader && voter && !ec);
  ElectWithFollower(*leader, *voter, 1000);
  ReplicateToFollower(*leader, *voter, 1000, 1000);

  LogPosition edit;
  assert(!leader->Submit(1100, 1, "Steve", edit));
  const auto now = 1100 + age;
  ReplicateToFollower(*leader, *voter, 1101, now);
  ReplicaView view;
  assert(!leader->GetView(view) && view.leader_ready && view.applied == edit.index);
  assert(b.log.back().data == "Steve");

  // Count contact from the request at 1100. The worker handling the
  // reply now cannot tell how long it sat in the queue.
  assert(!leader->Tick(now) && !leader->GetView(view));
  assert(view.term == edit.term && view.committed == edit.index && view.applied == edit.index);
  if (age < timing.election_timeout_ms) {
    assert(view.leader_ready && view.role == Role::kLeader);
  } else {
    assert(!view.leader_ready && view.role == Role::kFollower);
    assert(leader->TakeRequests().empty());
    assert(leader->Submit(now, edit.term, "Shirley", edit) == std::errc::operation_not_permitted);
    assert(a.log.back().data == "Steve");
  }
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

  assert(!driver->ChangeVoters(41, InitialVoters({"a"}), {"a", "b"}));
  assert(!driver->SetElectionTiming(42, 60, 0, 10));
  assert(!driver->Tick(80));
  expect_catchup(true);
  assert(!driver->Tick(81));
  expect_catchup(false);

  assert(!driver->ChangeVoters(82, InitialVoters({"a"}), {"a", "b"}));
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
  assert(!driver->ChangeVoters(41, InitialVoters(), {"a", "b", "c"}));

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
  assert(!driver->ChangeVoters(41, InitialVoters({"a"}), {"a", "b", "c"}));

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
  assert(!driver->ChangeVoters(43, InitialVoters({"a"}), {"a", "b"}));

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

void CheckVoterChangeBudget() {
  Disk disk;
  auto options = kTiming;
  options.max_bytes_per_append = 4;
  options.max_voters_per_append = 3;

  std::error_code ec;
  auto driver = Driver::Open(
      Config({"a"}), options, std::make_unique<MemoryStorage>(disk), {}, 0,
      [](uint64_t, const LogEntry&) { return std::error_code{}; }, ec);
  assert(driver && !ec && !driver->Tick(40));

  const auto initial = InitialVoters({"a"});
  ReplicaView view;
  assert(driver->ChangeVoters(41, initial, {"a", "bcd"}) == std::errc::message_size);
  assert(driver->ChangeVoters(41, initial, {"a", "b", "c"}) == std::errc::message_size);
  assert(!driver->GetView(view) && view.leader_ready && !view.changing_voters);
  assert(view.configuration_index == 0 && view.replication.empty());
  assert(disk.log.size() == 1 && driver->TakeRequests().empty());

  LogPosition position;
  assert(!driver->Submit(42, 1, "yes", position) && position.index == 2);

  disk.reject_final_configuration = true;
  assert(driver->ChangeVoters(43, initial, {"a", "b"}) == std::errc::invalid_argument);
  assert(!driver->GetView(view) && !view.changing_voters && view.replication.empty());
  assert(disk.log.size() == 2 && driver->TakeRequests().empty());
  disk.reject_final_configuration = false;

  assert(!driver->ChangeVoters(44, initial, {"a", "b"}));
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

void CheckAppendLimits() {
  Disk disk;
  auto options = kTiming;
  options.max_entries_per_append = 1;
  options.max_bytes_per_append = 4;
  options.max_voters_per_append = 2;

  std::error_code ec;
  auto driver = Driver::Open(
      Config(), options, std::make_unique<MemoryStorage>(disk), {}, 0,
      [](uint64_t, const LogEntry&) { return std::error_code{}; }, ec);
  assert(driver && !ec);

  const protocol::AppendHeader header{
      .route = {.group = "g", .from = "b", .to = "a"}, .term = 1, .previous = {}, .leader_commit = 0};
  protocol::AppendResponse reply;

  const LogEntryView noop{.term = 1, .kind = EntryKind::kNoOp};
  const std::array too_many{noop, noop};
  assert(driver->ReceiveAppend(1, header, too_many, reply) == std::errc::message_size);

  const LogEntryView too_large{.term = 1, .kind = EntryKind::kData, .data = "large"};
  assert(driver->ReceiveAppend(1, header, {&too_large, 1}, reply) == std::errc::message_size);

  const std::vector<std::string> voters{"a", "b"};
  const std::vector<std::string> old_voters{"a"};
  const LogEntryView joint{.term = 1, .kind = EntryKind::kConfiguration, .voters = voters, .old_voters = old_voters};
  assert(driver->ReceiveAppend(1, header, {&joint, 1}, reply) == std::errc::message_size);

  const LogEntry empty{.term = 1, .kind = EntryKind::kNoOp, .data = {}, .voters = {}};
  AppendWrite write;
  assert(driver->PrepareAppend(1, {header, {empty, empty}}, write) == std::errc::message_size);

  const LogEntry config{.term = 1, .kind = EntryKind::kConfiguration, .data = {}, .voters = {voters, old_voters}};
  assert(driver->PrepareAppend(1, {header, {config}}, write) == std::errc::message_size);
  assert(disk.log.empty() && disk.term_vote.term == 0 && driver->NextDeadline() == 40);

  assert(!driver->ReceiveAppend(1, header, {}, reply) && reply.success);

  const LogEntryView accepted{.term = 1, .kind = EntryKind::kData, .data = "fits"};
  assert(!driver->ReceiveAppend(1, header, {&accepted, 1}, reply) && reply.success);
  assert(disk.log.size() == 1 && disk.log.front().data == "fits");
}

}  // namespace
}  // namespace quorumkit::raft::test

int main() {
  quorumkit::raft::test::RejectUnreadableConfiguration();
  quorumkit::raft::test::ObserveFollowingBeforeApply();
  quorumkit::raft::test::ChangeElectionTiming();
  for (auto age : {999u, 1000u, 1001u}) quorumkit::raft::test::DelayedQuorumCheck(age);
  quorumkit::raft::test::CatchupUsesElectionTimeout();
  quorumkit::raft::test::EndCatchupOnStepdown(false);
  quorumkit::raft::test::EndCatchupOnStepdown(true);
  quorumkit::raft::test::RenewCatchupWhileLearnersRespond(true);
  quorumkit::raft::test::RenewCatchupWhileLearnersRespond(false);
  quorumkit::raft::test::ScheduleCampaignDuringHeartbeats();
  quorumkit::raft::test::WaitForLearnerMatch(0);
  quorumkit::raft::test::WaitForLearnerMatch(1);
  quorumkit::raft::test::IgnorePreVoteFromClosedDriver();
  quorumkit::raft::test::ConsumeElectionReplyTickets();
  quorumkit::raft::test::ResumeAfterTransferRefusal();
  quorumkit::raft::test::WaitBeforeCampaigning();
  quorumkit::raft::test::HoldVotesAfterLeaderContact();
  quorumkit::raft::test::HoldVotesAfterSnapshotAndReopen();
  quorumkit::raft::test::CheckVoterChangeBudget();
  quorumkit::raft::test::CheckAppendLimits();
}
