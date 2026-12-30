#include <cassert>
#include <stdexcept>
#include <string>

#include "notebook.hpp"
#include "records.hpp"

namespace quorumkit::paxos::test {
namespace {

// Is the log full at slot 65,536? One vote at the far end of a
// window fills the log with holes. Save the first hole. Exactly one
// new command should fit. Start with a sparse disk to skip 65,535 saves.
const Options kOne{"fees", 0, {1, 1, 1}, "name/1"};

void OneMoreRequest() {
  constexpr Slot cut = 2 * kMaxSlots;
  constexpr Slot end = cut + kMaxSlots;
  Notebook disk;
  disk.Seed(7, EncodeGeneration(kOne, "name/1", 7, {cut, "Steve"}, {1, {{end, {1, std::string("Alice")}}}}));
  {
    auto desk = Driver::Reopen(kOne, disk);
    const auto step = desk.Prepare();
    assert(step.ready.size() == kMaxSlots);
    assert(step.ready.front().slot == cut + 1 && !step.ready.front().command);
    assert(step.ready.back().slot == end && step.ready.back().command == "Alice");
    const auto status = desk.GetStatus();
    assert(status.last_open == end && status.issued == end && status.Headroom() == 0);
    assert(status.checkpoint_bytes == 5);
    const auto full = disk.image;
    Reject<LogFull>([&] { (void)desk.Submit("Bob"); });
    Reject<LogFull>([&] { (void)desk.BeginReadBarrier(); });
    assert(full == disk.image);

    desk.SaveCheckpoint({cut + 1, "Steve"});
    assert(desk.GetStatus().Headroom() == 1);
    assert(desk.Submit("Bob").submitted == end + 1);
    assert(desk.GetStatus().Headroom() == 0);
    Reject<LogFull>([&] { (void)desk.BeginReadBarrier(); });
    desk.SaveCheckpoint({end, "Alice"});
  }

  auto back = Driver::Reopen(kOne, disk);
  assert(back.GetCheckpoint().value().state == "Alice");
  const auto next = back.Prepare();
  assert(next.ready.size() == 1 && next.ready.front().command == "Bob");
  assert(back.BeginReadBarrier().started_read.value().slot == end + 2);
}

void LastTicket() {
  Notebook disk;
  disk.Seed(10, EncodeGeneration(kOne, "name/1", 10, {kLastSlot - 1, "Alice"}, {4, {}}));
  {
    auto desk = Driver::Reopen(kOne, disk);
    (void)desk.Prepare();
    assert(desk.GetStatus().last_open == kLastSlot && desk.GetStatus().Headroom() == 1);
    const auto read = desk.BeginReadBarrier();
    assert(desk.GetStatus().Headroom() == 0);
    assert(read.started_read.value().slot == kLastSlot);
    assert(read.ready.at(0).barrier == read.started_read);
  }

  auto back = Driver::Reopen(kOne, disk);
  const auto read = back.Prepare();
  assert(read.ready.at(0).barrier.value().slot == kLastSlot);
  back.SaveCheckpoint({kLastSlot, "Alice"});
  const auto last = disk.image;
  Reject<LogFull>([&] { (void)back.Submit("Bob"); });
  Reject<LogFull>([&] { (void)back.BeginReadBarrier(); });
  assert(disk.image == last && back.Prepare().ready.empty());
  assert(back.GetStatus().delivered == kLastSlot);
  assert(back.GetStatus().issued == kLastSlot && back.GetStatus().Headroom() == 0);
}

void LastRequest() {
  const Options learner{"fees", 1, {3, 2, 2}, "name/1"};
  const Options owner{"fees", 0, learner.quorum, "name/1"};
  Notebook disk;
  disk.Seed(10, EncodeGeneration(learner, "name/1", 10, {kLastSlot - 1, "Alice"}, {4, {}}));
  auto b = Driver::Reopen(learner, disk);
  assert(!b.GetStatus().Headroom() && b.GetStatus().last_open == kLastSlot);
  const auto gap = DecodeMessage(owner, 1, To(b.CatchUp(0), 0), "name/1").value();
  assert(gap.slot == kLastSlot && gap.last == kLastSlot);
  const auto decision = EncodeMessage(owner, {Kind::kDecision, 4, kLastSlot, "Bob"}, "name/1");
  assert(b.Receive(0, decision).ready.at(0).command == "Bob");
  assert(b.CatchUp(0).outgoing.empty());
}

void LateVoter() {
  const Options first{"fees", 0, {3, 2, 2}, "name/1"};
  const Options second{"fees", 1, first.quorum, "name/1"};
  const Options third{"fees", 2, first.quorum, "name/1"};
  Notebook left, right, late;
  left.Seed(9, EncodeGeneration(first, "name/1", 9, {kMaxSlots, "Alice"}, {1, {}}));
  right.Seed(8, EncodeGeneration(second, "name/1", 8, {kMaxSlots, "Alice"}, {1, {}}));
  auto a = Driver::Reopen(first, left);
  auto b = Driver::Reopen(second, right);
  auto c = Driver::Create(third, late);
  const auto promise = b.Receive(0, To(a.Prepare(), 1));
  (void)a.Receive(1, To(promise, 0));

  // C has neither the earlier entries nor room for this one.
  const auto proposal = a.Submit("Bob");
  const auto saved = late.image;
  assert(proposal.submitted == kMaxSlots + 1);
  assert(c.Receive(0, To(proposal, 2)).outgoing.empty());
  const auto vote = b.Receive(0, To(proposal, 1));
  const auto decision = a.Receive(1, To(vote, 0));
  assert(c.Receive(0, To(decision, 2)).ready.empty());
  assert(late.image == saved);

  const auto report = a.Receive(2, To(c.Prepare(), 0));
  const auto request = c.Receive(0, To(report, 2));
  const auto page = a.Receive(2, To(request, 0));
  const auto recovery = c.Receive(0, To(page, 2));
  assert(recovery.restored.value().state == "Alice" && recovery.ready.empty());
  const auto reply = b.Receive(2, To(recovery, 1));
  assert(c.Receive(1, To(reply, 2)).ready.at(0).command == "Bob");
  assert(c.Submit("Carol").submitted == kMaxSlots + 2);
}

}  // namespace
}  // namespace quorumkit::paxos::test

int main() {
  quorumkit::paxos::test::OneMoreRequest();
  quorumkit::paxos::test::LastTicket();
  quorumkit::paxos::test::LastRequest();
  quorumkit::paxos::test::LateVoter();
}
