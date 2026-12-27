#include "driver_fixture.hpp"

namespace quorumkit::raft::test {
namespace {

// Ada and Bo each asked A who could vote. Ada adds B and removes it
// again in the same term. Can Bo still use his original approval?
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
  MembershipView ada, bo;
  assert(!leader->BeginMembershipRead(40, 1, read));
  assert(!leader->CheckMembershipRead(read, ada));
  assert(!leader->BeginMembershipRead(41, 1, read));
  assert(!leader->CheckMembershipRead(read, bo));

  assert(!leader->ChangeVoters(42, ada, {"a", "b"}));
  const auto deadline = leader->NextDeadline();
  assert(leader->ChangeVoters(42, bo, {"a", "c"}) == std::errc::operation_in_progress);
  assert(leader->ChangeVoters(42, ada, {"a", "b"}) == std::errc::operation_in_progress);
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
    assert(leader->ChangeVoters(now, bo, {"a", "c"}) == std::errc::operation_in_progress);
    assert(!leader->Tick(now));
    ReplicateToFollower(*leader, *voter, now, now);
  }

  assert(!leader->BeginMembershipRead(73, 1, read));
  ReplicateToFollower(*leader, *voter, 73, 73);
  assert(!leader->CheckMembershipRead(read, ada));
  assert(ada.configuration_index == 3 && ada.voters.peers == Config().initial_voters.peers);
  assert(leader->ChangeVoters(74, bo, {"a", "c"}) == std::errc::operation_not_permitted);

  // An administrator can list the same voters in a different order.
  std::swap(ada.voters.peers.front(), ada.voters.peers.back());
  assert(!leader->ChangeVoters(75, ada, {"a"}));
  ReplicateToFollower(*leader, *voter, 75, 75);
  assert(!leader->BeginMembershipRead(76, 1, read));
  assert(!leader->CheckMembershipRead(read, ada));
  assert(ada.term == bo.term && ada.voters.peers == bo.voters.peers);
  assert(ada.configuration_index == 5 && bo.configuration_index == 0);

  // B still has a peer number. It no longer has a vote.
  auto wrong = ada;
  wrong.voters.peers = {"b"};
  assert(leader->ChangeVoters(77, wrong, {"a", "c"}) == std::errc::operation_not_permitted);

  assert(leader->ChangeVoters(77, bo, {"a", "c"}) == std::errc::operation_not_permitted);
  assert(leader->ChangeVoters(77, bo, {"a"}) == std::errc::operation_not_permitted);
  assert(a.log.size() == 5 && leader->TakeRequests().empty());
  assert(!leader->ChangeVoters(77, ada, {"a", "c"}));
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
}
