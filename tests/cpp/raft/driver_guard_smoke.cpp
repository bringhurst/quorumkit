#include "driver_fixture.hpp"

namespace quorumkit::raft::test {
namespace {

// Alice and Bob each asked A who could vote. Alice adds B and removes it
// again in the same term. Can Bob still use his original approval?
void DelayedApproval() {
  Disk a, b;
  std::error_code ec;
  const auto apply = [](uint64_t, const LogEntry&) { return std::error_code{}; };
  auto leader = Driver::Open(Config({"a"}), kTiming, std::make_unique<MemoryStorage>(a), {}, 0, apply, ec);
  auto learner = Config({});
  learner.local_peer = "b";
  auto voter = Driver::Open(learner, kTiming, std::make_unique<MemoryStorage>(b), {}, 0, apply, ec);
  assert(leader && voter && !ec && !leader->Tick(40));

  MembershipRead read;
  MembershipView alice, bob;
  assert(!leader->BeginMembershipRead(40, 1, read));
  assert(!leader->CheckMembershipRead(read, alice));
  assert(!leader->BeginMembershipRead(41, 1, read));
  assert(!leader->CheckMembershipRead(read, bob));

  assert(!leader->ChangeVoters(42, alice, {"a", "b"}));
  const auto deadline = leader->NextDeadline();
  assert(leader->ChangeVoters(42, bob, {"a", "c"}) == std::errc::operation_in_progress);
  assert(leader->ChangeVoters(42, alice, {"a", "b"}) == std::errc::operation_in_progress);
  assert(leader->TransferLeadership(42, 1, "b") == std::errc::operation_in_progress);
  assert(leader->NextDeadline() == deadline);

  const auto probe = leader->TakeRequests();
  assert(probe.size() == 1 && probe.front().token.peer == "b");
  const auto& packet = std::get<protocol::AppendRequest>(probe.front().request);
  protocol::AppendResponse response;
  assert(!voter->ReceiveAppend(42, packet.header, {}, response) && !response.success);
  const Reply reply = response;
  assert(!leader->Complete(42, probe.front().token, &reply));
  assert(a.log.size() == 1);

  // B catches up. Each tick sends one more entry to B.
  for (TimeMs now : {52, 62, 72}) {
    assert(leader->ChangeVoters(now, bob, {"a", "c"}) == std::errc::operation_in_progress);
    assert(!leader->Tick(now));
    ReplicateToFollower(*leader, *voter, now, now);
  }

  assert(!leader->BeginMembershipRead(73, 1, read));
  ReplicateToFollower(*leader, *voter, 73, 73);
  assert(!leader->CheckMembershipRead(read, alice));
  assert(alice.configuration_index == 3 && alice.voters.peers == Config().initial_voters.peers);
  assert(leader->ChangeVoters(74, bob, {"a", "c"}) == std::errc::operation_not_permitted);

  // The same voters can appear in a different order on Alice's form.
  std::swap(alice.voters.peers.front(), alice.voters.peers.back());
  assert(!leader->ChangeVoters(75, alice, {"a"}));
  ReplicateToFollower(*leader, *voter, 75, 75);
  assert(!leader->BeginMembershipRead(76, 1, read));
  assert(!leader->CheckMembershipRead(read, alice));
  assert(alice.term == bob.term && alice.voters.peers == bob.voters.peers);
  assert(alice.configuration_index == 5 && bob.configuration_index == 0);

  // B still has a peer number. It no longer has a vote.
  auto wrong = alice;
  wrong.voters.peers = {"b"};
  assert(leader->ChangeVoters(77, wrong, {"a", "c"}) == std::errc::operation_not_permitted);

  assert(leader->ChangeVoters(77, bob, {"a", "c"}) == std::errc::operation_not_permitted);
  assert(leader->ChangeVoters(77, bob, {"a"}) == std::errc::operation_not_permitted);
  assert(a.log.size() == 5 && leader->TakeRequests().empty());
  assert(!leader->ChangeVoters(77, alice, {"a", "c"}));
}

// A and B are the old voters. Delay C's first answer until two fees
// have reached A's disk. C alone cannot help A commit either fee.
void ChargeDuringCatchup(bool enabled, bool timeout) {
  Disk a, b, c;
  auto timing = kTiming;
  timing.write_during_catchup = enabled;
  timing.voter_catchup_timeout_ms = 20;
  const auto apply = [](uint64_t, const LogEntry&) { return std::error_code{}; };
  std::error_code ec;
  auto leader = Driver::Open(Config(), timing, std::make_unique<MemoryStorage>(a), {}, 0, apply, ec);
  auto config = Config();
  config.local_peer = "b";
  auto voter = Driver::Open(config, timing, std::make_unique<MemoryStorage>(b), {}, 0, apply, ec);
  auto empty = Config({});
  empty.local_peer = "c";
  auto learner = Driver::Open(empty, timing, std::make_unique<MemoryStorage>(c), {}, 0, apply, ec);
  assert(leader && voter && learner && !ec);
  ElectWithFollower(*leader, *voter, 40);
  ReplicateToFollower(*leader, *voter, 40, 40);

  assert(!leader->ChangeVoters(41, InitialVoters(), {"a", "b", "c"}));
  const auto first = leader->TakeRequests();
  assert(first.size() == 2 && first[0].token.peer == "b" && first[1].token.peer == "c");
  const Reply atOne = ReceiveBatch(*voter, first[0], 41);
  const Reply missing = ReceiveBatch(*learner, first[1], 41);
  assert(!std::get<protocol::AppendResponse>(missing).success);
  assert(!leader->Complete(41, first[0].token, &atOne));

  const Driver::Proposal fees[] = {{1, "7"}, {1, "2"}};
  LogPosition last;
  auto result = leader->SubmitBatch(42, fees, last);
  if (!enabled) {
    assert(result == std::errc::operation_in_progress && a.log.size() == 1);
    return;
  }
  assert(!result && last.index == 3 && a.log.size() == 3);
  assert(leader->ChangeVoters(42, InitialVoters(), {"a", "d"}) == std::errc::operation_in_progress);
  const auto pending = leader->TakeRequests();
  assert(pending.size() == 1 && pending.front().token.peer == "b");
  const auto& append = std::get<protocol::AppendRequest>(pending.front().request);
  assert(append.header.previous.index == 1 && append.entries.size() == 2);
  assert(!leader->Complete(43, first[1].token, &missing));

  assert(!leader->Tick(52));
  const auto suffix = leader->TakeRequests();
  assert(suffix.size() == 1 && suffix.front().token.peer == "c");
  const auto& copy = std::get<protocol::AppendRequest>(suffix.front().request);
  assert(copy.header.previous.index == 0 && copy.entries.size() == 3);
  const Reply learned = ReceiveBatch(*learner, suffix.front(), 52);
  assert(c.log.size() == 3 && c.log.back().data == "2" && b.log.size() == 1);
  const TimeMs now = timeout ? 61 : 60;
  assert(!leader->Complete(now, suffix.front().token, &learned));
  assert(leader->AppliedIndex() == 1 && a.log.size() == 3);

  // At the deadline the reservation expires first. B's reply still
  // commits the data. Only a live reservation may write the joint list.
  const Reply saved = ReceiveBatch(*voter, pending.front(), now);
  assert(b.log.size() == 3 && b.log.back().data == "2");
  assert(!leader->Complete(now, pending.front().token, &saved));
  ReplicaView view;
  assert(!leader->GetView(view) && view.applied == 3 && view.committed == 3);
  assert(view.changing_voters == !timeout);
  if (timeout) {
    assert(view.voters.peers == Config().initial_voters.peers && a.log.size() == 3);
    assert(!leader->Submit(now, 1, "1", last) && last.index == 4);
  } else {
    assert(a.log.size() == 4 && a.log.back().kind == EntryKind::kConfiguration);
    assert(a.log.back().voters.old_peers == Config().initial_voters.peers);
    assert(a.log.back().voters.peers == Config({"a", "b", "c"}).initial_voters.peers);
    assert(leader->Submit(now, 1, "1", last) == std::errc::operation_in_progress);
  }
}

// Start near the last signed index. The writer may use one more slot.
// A refused batch cannot spend either slot promised to the change.
void LastFee() {
  Disk disk;
  disk.term_vote.term = 1;
  disk.first = INT64_MAX - 3;
  const SnapshotMetadata image{.position = {1, INT64_MAX - 4}, .voters = Config({"a"}).initial_voters};
  Startup startup;
  startup.find_snapshot = [&](auto& found) {
    found = image;
    return std::error_code{};
  };
  startup.load_snapshot = [](const auto&) { return std::error_code{}; };
  auto timing = kTiming;
  timing.write_during_catchup = true;
  std::error_code ec;
  auto leader = Driver::Open(
      Config({"a"}), timing, std::make_unique<MemoryStorage>(disk), startup, 0,
      [](uint64_t, const LogEntry&) { return std::error_code{}; }, ec);
  assert(leader && !ec && !leader->Tick(40));
  MembershipRead read;
  MembershipView plan;
  assert(!leader->BeginMembershipRead(40, 2, read) && !leader->CheckMembershipRead(read, plan));
  assert(!leader->ChangeVoters(41, plan, {"a", "b"}));

  LogPosition last{};
  const Driver::Proposal pair[] = {{2, "7"}, {2, "2"}};
  assert(leader->SubmitBatch(42, pair, last) == std::errc::value_too_large && disk.log.size() == 1);
  assert(!leader->Submit(43, 2, "7", last) && last.index == INT64_MAX - 2);
  assert(leader->Submit(44, 2, "2", last) == std::errc::value_too_large && disk.log.size() == 2);
  assert(!leader->CancelVoterCatchup(45, 2));
  assert(!leader->Submit(46, 2, "2", last) && last.index == INT64_MAX - 1);
}

void CheckApproval() {
  Disk disk;
  std::error_code ec;
  auto leader = Driver::Open(
      Config({"a"}), kTiming, std::make_unique<MemoryStorage>(disk), {}, 0,
      [](uint64_t, const LogEntry&) { return std::error_code{}; }, ec);
  assert(leader && !ec && !leader->Tick(40));

  MembershipRead read;
  MembershipView current;
  assert(!leader->BeginMembershipRead(40, 1, read));
  assert(!leader->CheckMembershipRead(read, current));
  const auto reject = [&](const MembershipView& plan) {
    assert(leader->ChangeVoters(41, plan, {"a", "b"}) == std::errc::operation_not_permitted);
    assert(disk.log.size() == 1 && leader->TakeRequests().empty());
  };

  auto plan = current;
  ++plan.term;
  reject(plan);

  plan = current;
  plan.group = "other";
  reject(plan);

  plan = current;
  plan.voters.peers = {"b"};
  reject(plan);

  plan = current;
  plan.voters.peers = {"a", "a"};
  reject(plan);

  plan = current;
  plan.voters.old_peers = {"a", "b"};
  reject(plan);

  assert(leader->ChangeVoters(41, current, {}) == std::errc::invalid_argument);
  assert(leader->ChangeVoters(41, current, {"a", "a"}) == std::errc::invalid_argument);
  assert(leader->ChangeVoters(41, current, {"a", std::string("b\0c", 3)}) == std::errc::invalid_argument);
  assert(disk.log.size() == 1 && leader->TakeRequests().empty());

  assert(!leader->ChangeVoters(41, current, {"a", "b"}));
  const auto first = leader->TakeRequests();
  assert(first.size() == 1);
  assert(!leader->BeginMembershipRead(41, 1, read));
  assert(!leader->CheckMembershipRead(read, plan) && plan.target);
  assert(!leader->CancelVoterCatchup(41, 1));
  reject(plan);

  // A late reply to the canceled attempt cannot promote the next learner.
  assert(!leader->ChangeVoters(42, current, {"a", "b"}));
  const Reply ack = protocol::AppendResponse{.term = 1, .success = true, .last_index = 1};
  assert(!leader->Complete(43, first.front().token, &ack));
  assert(disk.log.size() == 1);
  assert(!leader->CancelVoterCatchup(44, 1));
}

}  // namespace
}  // namespace quorumkit::raft::test

int main() {
  quorumkit::raft::test::DelayedApproval();
  quorumkit::raft::test::CheckApproval();
  quorumkit::raft::test::ChargeDuringCatchup(false, false);
  quorumkit::raft::test::ChargeDuringCatchup(true, false);
  quorumkit::raft::test::ChargeDuringCatchup(true, true);
  quorumkit::raft::test::LastFee();
}
