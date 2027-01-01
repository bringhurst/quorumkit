#include "driver_fixture.hpp"

namespace quorumkit::raft::test {
namespace {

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

  MembershipRead roster;
  MembershipView view;
  assert(!sender->BeginMembershipRead(40, 1, roster));
  assert(!sender->CheckMembershipRead(roster, view));
  assert(other->CheckMembershipRead(roster, view) == std::errc::operation_not_permitted);
  assert(view.group == "g" && view.term == 1 && view.applied == 1 && view.configuration_index == 0);
  assert(view.voters.peers == Config({"a"}).initial_voters.peers && view.voters.old_peers.empty());
  assert(!view.target && first.log.size() == 1);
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

  MembershipRead roster;
  MembershipView membership;
  assert(driver->CheckMembershipRead(roster, membership) == std::errc::operation_not_permitted);
  assert(driver->BeginMembershipRead(40, 2, roster) == std::errc::operation_not_permitted);
  assert(driver->BeginMembershipRead(40, 1, roster) == std::errc::resource_unavailable_try_again);

  ReadQuorum read;
  assert(driver->BeginReadQuorum(40, 1, read) == std::errc::resource_unavailable_try_again);
  ack(40, driver->TakeRequests(), true);

  assert(!driver->Tick(50));
  const auto queued = driver->TakeRequests();
  assert(!driver->BeginMembershipRead(50, 1, roster));
  assert(!driver->BeginReadQuorum(50, 1, read) && driver->TakeRequests().empty());
  ack(51, queued, true);
  assert(driver->CheckReadQuorum(read) == std::errc::resource_unavailable_try_again);
  assert(driver->CheckMembershipRead(roster, membership) == std::errc::resource_unavailable_try_again);

  assert(!driver->Tick(60));
  const auto rejected = driver->TakeRequests();
  ack(61, rejected, false);
  ack(61, rejected, true);
  assert(driver->CheckReadQuorum(read) == std::errc::resource_unavailable_try_again);
  assert(driver->CheckMembershipRead(roster, membership) == std::errc::resource_unavailable_try_again);

  assert(!driver->Tick(70));
  ack(71, driver->TakeRequests(), true);
  assert(!driver->CheckReadQuorum(read) && disk.log.size() == 1);
  assert(!driver->CheckMembershipRead(roster, membership));
  assert(!membership.target && membership.voters.peers == Config().initial_voters.peers);

  ReadQuorum later;
  assert(!driver->BeginReadQuorum(71, 1, later));
  assert(driver->CheckReadQuorum(later) == std::errc::resource_unavailable_try_again);
  ack(72, driver->TakeRequests(), true);
  assert(!driver->CheckReadQuorum(later));

  assert(!driver->ChangeVoters(73, membership, {"a", "b", "c"}));
  assert(driver->CheckReadQuorum(later) == std::errc::operation_not_permitted);
  assert(driver->BeginReadQuorum(73, 1, read) == std::errc::operation_in_progress);
  assert(!driver->BeginMembershipRead(73, 1, roster));
  assert(!driver->CancelVoterCatchup(74, 1));
  const auto canceled = driver->TakeRequests();
  assert(canceled.size() == 2);
  for (const auto& request : canceled) {
    ack(74, {request}, true);
  }

  assert(!driver->CheckReadQuorum(later));
  assert(driver->CheckMembershipRead(roster, membership) == std::errc::resource_unavailable_try_again);

  assert(!driver->ChangeVoters(75, membership, {"a"}));
  ack(76, driver->TakeRequests(), true);
  ReplicaView view;
  assert(!driver->GetView(view));
  assert(!view.changing_voters && view.term == 1 && view.configuration_index == 3);
  assert(view.voters.peers == std::vector<std::string>{"a"} && view.applied == 3);
  assert(driver->CheckReadQuorum(later) == std::errc::operation_not_permitted);

  ReadQuorum current;
  assert(!driver->BeginReadQuorum(77, 1, current) && driver->TakeRequests().empty());
  assert(!driver->CheckReadQuorum(current));
  assert(driver->CheckMembershipRead(roster, membership) == std::errc::operation_not_permitted);
  assert(!driver->BeginMembershipRead(77, 1, roster));
  assert(!driver->CheckMembershipRead(roster, membership) && !membership.target);

  protocol::AppendResponse response;
  const protocol::AppendHeader new_leader{
      .route = {.group = "g", .from = "b", .to = "a"}, .term = 2, .previous = {1, 3}, .leader_commit = 3};
  assert(!driver->ReceiveAppend(78, new_leader, {}, response) && response.success);
  assert(driver->CheckReadQuorum(current) == std::errc::operation_not_permitted);
  assert(driver->CheckMembershipRead(roster, membership) == std::errc::operation_not_permitted);
  assert(driver->BeginMembershipRead(78, 2, roster) == std::errc::operation_not_permitted);
  assert(membership.term == 1 && membership.configuration_index == 3);
}

// A is the front desk, B the north office and C the archive. B replies
// in time for Alice and Bob. C's reply arrives during Dave's round.
// Can A count it for Dave too?
void SeparateReadRounds() {
  Disk disk;
  std::error_code ec;
  auto leader = Driver::Open(
      Config({"a", "b", "c"}), kTiming, std::make_unique<MemoryStorage>(disk), {}, 0,
      [](uint64_t, const LogEntry&) { return std::error_code{}; }, ec);
  assert(leader && !ec && !leader->Tick(40));

  for (const auto term : {0u, 1u}) {
    const auto election = leader->TakeRequests();
    assert(election.size() == 2);
    const Reply vote = protocol::VoteResponse{.term = term, .granted = true, .previous_term = {}};
    assert(!leader->Complete(40, election.front().token, &vote));
  }

  const Reply saved = protocol::AppendResponse{.term = 1, .success = true, .last_index = 1, .read_only = {}};
  const auto opening = leader->TakeRequests();
  assert(opening.size() == 2);
  for (const auto& request : opening) {
    assert(!leader->Complete(40, request.token, &saved));
  }
  assert(leader->AppliedIndex() == 1);

  ReadQuorum first;
  assert(!leader->BeginReadQuorum(41, 1, first));
  const auto one = leader->TakeRequests();
  assert(one.size() == 2 && one[0].token.peer == "b" && one[1].token.peer == "c");
  assert(!leader->Complete(42, one[0].token, &saved));
  assert(!leader->CheckReadQuorum(first));

  // Dave joined after the requests went out. The second round can
  // contact B immediately. C still has the first request in flight.
  ReadQuorum second;
  assert(!leader->BeginReadQuorum(42, 1, second));
  const auto two = leader->TakeRequests();
  assert(two.size() == 1 && two[0].token.peer == "b");
  assert(!leader->Complete(43, one[1].token, &saved));
  assert(leader->CheckReadQuorum(second) == std::errc::resource_unavailable_try_again);

  // B's fresh reply arrives after C takes over. Neither round can
  // authorize another read in the new term.
  protocol::AppendResponse response;
  const protocol::AppendHeader takeover{
      .route = {.group = "g", .from = "c", .to = "a"}, .term = 2, .previous = {1, 1}, .leader_commit = 1};
  assert(!leader->ReceiveAppend(44, takeover, {}, response) && response.success);
  assert(!leader->Complete(45, two[0].token, &saved));
  assert(leader->CheckReadQuorum(first) == std::errc::operation_not_permitted);
  assert(leader->CheckReadQuorum(second) == std::errc::operation_not_permitted);
  assert(disk.log.size() == 1);
}

// C replies to a fresh append while D is still catching up. A needs B.
void ReadWithLearners() {
  Disk a, b;
  std::error_code ec;
  const auto apply = [](uint64_t, const LogEntry&) { return std::error_code{}; };
  auto leader = Driver::Open(Config(), kTiming, std::make_unique<MemoryStorage>(a), {}, 0, apply, ec);
  auto config = Config();
  config.local_peer = "b";
  auto voter = Driver::Open(config, kTiming, std::make_unique<MemoryStorage>(b), {}, 0, apply, ec);
  assert(leader && voter && !ec);
  ElectWithFollower(*leader, *voter, 40);
  ReplicateToFollower(*leader, *voter, 40, 40);

  const std::vector<std::string> target{"a", "b", "c", "d"};
  assert(!leader->ChangeVoters(41, InitialVoters(), target));
  assert(leader->ChangeVoters(41, InitialVoters(), {"a"}) == std::errc::operation_in_progress);
  const auto first = leader->TakeRequests();
  assert(first.size() == 3);
  for (const auto& sent : first) {
    assert(!leader->Complete(42, sent.token, nullptr));
  }

  MembershipRead read;
  MembershipView view;
  assert(!leader->BeginMembershipRead(43, 1, read));
  const auto fresh = leader->TakeRequests();
  assert(fresh.size() == 3 && fresh[0].token.peer == "b" && fresh[1].token.peer == "c");

  const Reply reply = protocol::AppendResponse{.term = 1, .success = true, .last_index = 1};
  assert(!leader->Complete(44, fresh[1].token, &reply));
  assert(leader->CheckMembershipRead(read, view) == std::errc::resource_unavailable_try_again);
  assert(!leader->Complete(45, fresh[0].token, &reply));
  assert(!leader->CheckMembershipRead(read, view));
  assert(view.voters.peers == config.initial_voters.peers && view.target == target);

  assert(!leader->CancelVoterCatchup(46, 1));
  assert(!leader->Complete(47, fresh[2].token, &reply));
  assert(view.target == target && a.log.size() == 1);
  assert(!leader->BeginMembershipRead(48, 1, read));
  ReplicateToFollower(*leader, *voter, 48, 48);
  assert(!leader->CheckMembershipRead(read, view));
  assert(!view.target && view.voters.peers == config.initial_voters.peers);
}

// B joins A. Read during catch-up, then again after A writes the joint entry.
// The second answer must show the joint voters even with the final entry on disk.
void ReadDuringPromotion() {
  Disk disk;
  std::error_code ec;
  auto driver = Driver::Open(
      Config({"a"}), kTiming, std::make_unique<MemoryStorage>(disk), {}, 0,
      [](uint64_t, const LogEntry&) { return std::error_code{}; }, ec);
  assert(driver && !ec && !driver->Tick(40));

  const auto target = Config().initial_voters.peers;
  assert(!driver->ChangeVoters(41, InitialVoters({"a"}), target));
  ReadQuorum data;
  assert(driver->BeginReadQuorum(41, 1, data) == std::errc::operation_in_progress);

  MembershipRead catchup;
  MembershipView view;
  assert(!driver->BeginMembershipRead(41, 1, catchup));
  assert(!driver->CheckMembershipRead(catchup, view));
  assert(view.target == target && view.applied == 1 && view.configuration_index == 0);
  assert(view.voters.peers == Config({"a"}).initial_voters.peers && view.voters.old_peers.empty());
  assert(disk.log.size() == 1);

  const auto ack = [&](TimeMs now, uint64_t index) {
    const auto requests = driver->TakeRequests();
    assert(requests.size() == 1 && requests.front().token.peer == "b");
    const auto& packet = std::get<protocol::AppendRequest>(requests.front().request);
    assert(packet.header.previous.index + packet.entries.size() == index);

    const Reply reply = protocol::AppendResponse{.term = 1, .success = true, .last_index = index};
    assert(!driver->Complete(now, requests.front().token, &reply));
  };

  ack(42, 1);
  assert(disk.log.size() == 2 && !disk.log.back().voters.old_peers.empty());
  assert(driver->CheckMembershipRead(catchup, view) == std::errc::operation_not_permitted);

  MembershipRead joint;
  assert(!driver->BeginMembershipRead(43, 1, joint));
  assert(disk.log.size() == 3 && disk.log.back().kind == EntryKind::kNoOp);
  assert(driver->CheckMembershipRead(joint, view) == std::errc::resource_unavailable_try_again);
  assert(view.applied == 1);

  ack(44, 3);
  assert(disk.log.size() == 4 && disk.log.back().voters.old_peers.empty());
  ReplicaView local;
  assert(!driver->GetView(local) && local.configuration_index == 4 && local.voters.old_peers.empty());

  disk.unreadable_kind = 2;
  assert(driver->CheckMembershipRead(joint, view) == std::errc::illegal_byte_sequence);
  assert(view.applied == 1 && view.voters.old_peers.empty());
  disk.unreadable_kind.reset();

  assert(!driver->CheckMembershipRead(joint, view));
  assert(view.target == target && view.applied == 3 && view.configuration_index == 2);
  assert(view.voters.peers == target && view.voters.old_peers == Config({"a"}).initial_voters.peers);

  assert(!driver->SaveSnapshot(45, [](const SnapshotMetadata& image) {
    assert(image.position.index == 3 && !image.voters.old_peers.empty());
    return SnapshotPublication{.error = {}, .published = true};
  }));
  assert(disk.first == 4 && disk.log.size() == 1);
  assert(!driver->CheckMembershipRead(joint, view));
  assert(view.configuration_index == 3 && view.target == target && !view.voters.old_peers.empty());

  // The final list is still waiting for B. A second read needs its own barrier.
  MembershipRead final;
  assert(!driver->BeginMembershipRead(46, 1, final));
  assert(disk.log.size() == 2 && disk.log.back().kind == EntryKind::kNoOp);
  assert(driver->CheckMembershipRead(final, view) == std::errc::resource_unavailable_try_again);
  ack(47, 5);
  assert(view.target == target && !view.voters.old_peers.empty());
  assert(!driver->CheckMembershipRead(final, view));
  assert(view.applied == 5 && view.configuration_index == 4 && !view.target);

  MembershipRead stable;
  assert(!driver->BeginMembershipRead(55, 1, stable));
  assert(driver->CheckMembershipRead(stable, view) == std::errc::resource_unavailable_try_again);
  ack(56, 5);
  assert(!driver->CheckMembershipRead(stable, view));
  assert(!view.target && view.voters.old_peers.empty() && view.voters.peers == target);
  assert(view.applied == 5 && view.configuration_index == 4 && disk.log.size() == 2);

  assert(!driver->TransferLeadership(57, 1, "b"));
  assert(driver->ChangeVoters(57, view, {"a"}) == std::errc::operation_in_progress);
  assert(driver->CheckMembershipRead(stable, view) == std::errc::operation_in_progress);
  assert(driver->CheckMembershipRead(final, view) == std::errc::operation_in_progress);
  assert(driver->BeginMembershipRead(58, 1, stable) == std::errc::operation_in_progress);

  protocol::AppendResponse reply;
  const protocol::AppendHeader next{
      .route = {.group = "g", .from = "b", .to = "a"}, .term = 2, .previous = {1, 5}, .leader_commit = 5};
  assert(!driver->ReceiveAppend(59, next, {}, reply) && reply.success);
  assert(driver->CheckMembershipRead(final, view) == std::errc::operation_not_permitted);
  assert(view.term == 1 && view.configuration_index == 4);
}

void ReopenMembership() {
  Disk disk;
  std::error_code ec;
  const auto apply = [](uint64_t, const LogEntry&) { return std::error_code{}; };
  auto driver = Driver::Open(Config({"a"}), kTiming, std::make_unique<MemoryStorage>(disk), {}, 0, apply, ec);
  assert(driver && !ec && !driver->Tick(40));

  MembershipRead read;
  MembershipView view;
  assert(!driver->BeginMembershipRead(40, 1, read));
  assert(!driver->CheckMembershipRead(read, view));
  assert(view.configuration_index == 0);

  std::optional<SnapshotMetadata> saved;
  assert(!driver->SaveSnapshot(41, [&](const SnapshotMetadata& image) {
    saved = image;
    return SnapshotPublication{.error = {}, .published = true};
  }));
  assert(driver->CheckMembershipRead(read, view) == std::errc::operation_not_permitted);
  assert(driver->ChangeVoters(42, view, {"a", "b"}) == std::errc::operation_not_permitted);
  assert(!driver->BeginMembershipRead(42, 1, read));
  assert(!driver->CheckMembershipRead(read, view) && view.configuration_index == 1);
  driver.reset();

  Startup startup;
  startup.find_snapshot = [&](std::optional<SnapshotMetadata>& image) {
    image = saved;
    return std::error_code{};
  };
  startup.load_snapshot = [](const SnapshotMetadata&) { return std::error_code{}; };
  driver = Driver::Open(Config(), kTiming, std::make_unique<MemoryStorage>(disk), startup, 42, apply, ec);
  assert(driver && !ec && !driver->Tick(82));
  assert(driver->CheckMembershipRead(read, view) == std::errc::operation_not_permitted);
  assert(view.term == 1 && view.applied == 1);
  assert(driver->ChangeVoters(82, view, {"a", "b"}) == std::errc::operation_not_permitted);

  assert(!driver->BeginMembershipRead(82, 2, read));
  assert(!driver->CheckMembershipRead(read, view));
  assert(view.term == 2 && view.applied == 2 && view.configuration_index == 1);
  assert(view.voters.peers == Config({"a"}).initial_voters.peers && !view.target);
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

  // A disk can already contain the requested bytes before the voter
  // learns the commit. Reject foreign positions even while behind.
  const LogPosition edit{3, 3};
  assert(driver->CheckApplied("g", edit) == std::errc::resource_unavailable_try_again);
  assert(driver->CheckApplied("fees", edit) == std::errc::invalid_argument);
  assert(driver->CheckApplied("g", {0, 3}) == std::errc::invalid_argument);
  assert(driver->CheckApplied("g", {3, 0}) == std::errc::invalid_argument);
  assert(driver->CheckApplied("g", {3, UINT64_MAX}) == std::errc::invalid_argument);
  assert(driver->CheckApplied("g", {UINT64_MAX, 3}) == std::errc::invalid_argument);

  protocol::AppendResponse reply;
  const protocol::AppendHeader append{.route = {.group = "g", .from = "b", .to = "a"},
                                      .term = 4,
                                      .previous = {.term = 4, .index = 5},
                                      .leader_commit = 4};
  assert(!driver->ReceiveAppend(1, append, {}, reply) && reply.success);
  assert(!driver->ReadAppliedData(1, result) && result);
  assert(result->position.index == 3 && result->position.term == 3 && result->data == "applied");
  assert(!driver->CheckApplied("g", edit));
  assert(!driver->CheckApplied("g", {2, 2}));
  assert(driver->CheckApplied("g", {2, 3}) == std::errc::invalid_argument);
  assert(driver->CheckApplied("g", {4, 5}) == std::errc::resource_unavailable_try_again);
  assert(!driver->ReadAppliedData(4, result) && !result);
  assert(!driver->ReadAppliedData(5, result) && !result);

  assert(!driver->SaveSnapshot(2, [](const SnapshotMetadata& metadata) {
    assert(metadata.position.index == 4);
    return SnapshotPublication{.error = {}, .published = true};
  }));
  assert(driver->ReadAppliedData(3, result) == std::errc::result_out_of_range);
  assert(driver->ReadAppliedData(4, result) == std::errc::result_out_of_range);
  assert(!driver->ReadAppliedData(5, result) && !result);

  // A later snapshot still lets Bob read through Alice's correction.
  assert(!driver->CheckApplied("g", edit));
  assert(!driver->CheckApplied("g", {3, 4}));
  assert(driver->CheckApplied("g", {4, 3}) == std::errc::invalid_argument);
  assert(driver->CheckApplied("g", {2, 4}) == std::errc::invalid_argument);
  assert(driver->CheckApplied("fees", edit) == std::errc::invalid_argument);

  auto next = append;
  next.leader_commit = 5;
  assert(!driver->ReceiveAppend(3, next, {}, reply) && reply.success);
  assert(!driver->CheckApplied("g", {4, 5}));
  assert(driver->CheckApplied("g", {3, 5}) == std::errc::invalid_argument);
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
  assert(!leader->ChangeVoters(94, InitialVoters(), {"a", "b", "c"}));
  assert(leader->CheckReadLease(94, 1) == std::errc::operation_in_progress);
  assert(!leader->CancelVoterCatchup(95, 1));
  assert(!leader->CheckReadLease(99, 1));
  assert(!follower->ReceiveVote(141, newer, false, vote) && !vote.granted);
  assert(!follower->ReceiveVote(142, newer, false, vote) && vote.granted);
}

}  // namespace
}  // namespace quorumkit::raft::test

int main() {
  quorumkit::raft::test::WaitForReadBarrier();
  quorumkit::raft::test::WaitForReadQuorum();
  quorumkit::raft::test::SeparateReadRounds();
  quorumkit::raft::test::ReadWithLearners();
  quorumkit::raft::test::ReadDuringPromotion();
  quorumkit::raft::test::ReopenMembership();
  quorumkit::raft::test::ReadAppliedData();
  quorumkit::raft::test::RejectReadQuorumFromAnotherDriver();
  quorumkit::raft::test::ReadWithinLeaderLease();
}
