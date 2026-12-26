#include <cassert>
#include <stdexcept>
#include <string>

#include "notebook.hpp"
#include "records.hpp"

namespace quorumkit::paxos::test {
namespace {

// Is the shop full at slot 65,536? One vote at the far end of a
// window fills the log with holes. Save the first hole. Exactly one
// new order should fit. Start with a sparse disk to skip 65,535 saves.
const Options kOne{"moon", 0, {1, 1, 1}, "name/1"};

void OneMoreSale() {
  constexpr Slot cut = 2 * kMaxSlots;
  constexpr Slot end = cut + kMaxSlots;
  Notebook disk;
  disk.Seed(7, EncodeGeneration(kOne, "name/1", 7, {cut, "Steve"}, {1, {{end, {1, std::string("Ada")}}}}));
  {
    auto seller = Driver::Reopen(kOne, disk);
    const auto step = seller.Prepare();
    assert(step.ready.size() == kMaxSlots);
    assert(step.ready.front().slot == cut + 1 && !step.ready.front().command);
    assert(step.ready.back().slot == end && step.ready.back().command == "Ada");
    const auto full = disk.image;
    Reject<LogFull>([&] { (void)seller.Submit("Bo"); });
    Reject<LogFull>([&] { (void)seller.BeginReadBarrier(); });
    assert(full == disk.image);

    seller.SaveCheckpoint({cut + 1, "Steve"});
    assert(seller.Submit("Bo").submitted == end + 1);
    Reject<LogFull>([&] { (void)seller.BeginReadBarrier(); });
    seller.SaveCheckpoint({end, "Ada"});
  }

  auto back = Driver::Reopen(kOne, disk);
  assert(back.GetCheckpoint().value().state == "Ada");
  const auto next = back.Prepare();
  assert(next.ready.size() == 1 && next.ready.front().command == "Bo");
  assert(back.BeginReadBarrier().started_read.value().slot == end + 2);
}

void LastTicket() {
  Notebook disk;
  disk.Seed(10, EncodeGeneration(kOne, "name/1", 10, {kLastSlot - 1, "Ada"}, {4, {}}));
  {
    auto seller = Driver::Reopen(kOne, disk);
    (void)seller.Prepare();
    const auto read = seller.BeginReadBarrier();
    assert(read.started_read.value().slot == kLastSlot);
    assert(read.ready.at(0).barrier == read.started_read);
  }

  auto back = Driver::Reopen(kOne, disk);
  const auto read = back.Prepare();
  assert(read.ready.at(0).barrier.value().slot == kLastSlot);
  back.SaveCheckpoint({kLastSlot, "Ada"});
  const auto last = disk.image;
  Reject<LogFull>([&] { (void)back.Submit("Bo"); });
  Reject<LogFull>([&] { (void)back.BeginReadBarrier(); });
  assert(disk.image == last && back.Prepare().ready.empty());
  assert(back.GetStatus().delivered == kLastSlot);
}

void LastRequest() {
  const Options learner{"moon", 1, {3, 2, 2}, "name/1"};
  const Options owner{"moon", 0, learner.quorum, "name/1"};
  Notebook disk;
  disk.Seed(10, EncodeGeneration(learner, "name/1", 10, {kLastSlot - 1, "Ada"}, {4, {}}));
  auto b = Driver::Reopen(learner, disk);
  const auto gap = DecodeMessage(owner, 1, To(b.CatchUp(0), 0), "name/1").value();
  assert(gap.slot == kLastSlot && gap.last == kLastSlot);
  const auto sold = EncodeMessage(owner, {Kind::kDecision, 4, kLastSlot, "Bo"}, "name/1");
  assert(b.Receive(0, sold).ready.at(0).command == "Bo");
  assert(b.CatchUp(0).outgoing.empty());
}

void LateCashier() {
  const Options first{"moon", 0, {3, 2, 2}, "name/1"};
  const Options second{"moon", 1, first.quorum, "name/1"};
  const Options third{"moon", 2, first.quorum, "name/1"};
  Notebook left, right, late;
  left.Seed(9, EncodeGeneration(first, "name/1", 9, {kMaxSlots, "Ada"}, {1, {}}));
  right.Seed(8, EncodeGeneration(second, "name/1", 8, {kMaxSlots, "Ada"}, {1, {}}));
  auto a = Driver::Reopen(first, left);
  auto b = Driver::Reopen(second, right);
  auto c = Driver::Create(third, late);
  const auto promise = b.Receive(0, To(a.Prepare(), 1));
  (void)a.Receive(1, To(promise, 0));

  // C has neither the earlier sales nor room for this one.
  const auto order = a.Submit("Bo");
  const auto saved = late.image;
  assert(order.submitted == kMaxSlots + 1);
  assert(c.Receive(0, To(order, 2)).outgoing.empty());
  const auto vote = b.Receive(0, To(order, 1));
  const auto sale = a.Receive(1, To(vote, 0));
  assert(c.Receive(0, To(sale, 2)).ready.empty());
  assert(late.image == saved);

  const auto report = a.Receive(2, To(c.Prepare(), 0));
  const auto request = c.Receive(0, To(report, 2));
  const auto page = a.Receive(2, To(request, 0));
  const auto recovery = c.Receive(0, To(page, 2));
  assert(recovery.restored.value().state == "Ada" && recovery.ready.empty());
  const auto reply = b.Receive(2, To(recovery, 1));
  assert(c.Receive(1, To(reply, 2)).ready.at(0).command == "Bo");
  assert(c.Submit("Charlie").submitted == kMaxSlots + 2);
}

}  // namespace
}  // namespace quorumkit::paxos::test

int main() {
  quorumkit::paxos::test::OneMoreSale();
  quorumkit::paxos::test::LastTicket();
  quorumkit::paxos::test::LastRequest();
  quorumkit::paxos::test::LateCashier();
}
