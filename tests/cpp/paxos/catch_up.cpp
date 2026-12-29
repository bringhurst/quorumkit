#include <cassert>
#include <stdexcept>
#include <string>

#include "notebook.hpp"
#include "quorumkit/paxos/driver.hpp"

namespace quorumkit::paxos::test {
namespace {

// C hears about slots one and four. Can it ask for just two and three?
// Restart C with only its votes, then close the gap from A's checkpoint.
const Options kA{"fees", 0, {3, 2, 2}, "till/1"};
const Options kB{"fees", 1, kA.quorum, "till/1"};
const Options kC{"fees", 2, kA.quorum, "till/1"};

struct Desks {
  Notebook first, second, third;
  Driver a = Driver::Create(kA, first);
  Driver b = Driver::Create(kB, second);

  Desks() {
    const auto report = b.Receive(0, To(a.Prepare(), 1));
    (void)a.Receive(1, To(report, 0));
  }

  Step Choose(const Step& proposal) {
    const auto vote = b.Receive(0, To(proposal, 1));
    return a.Receive(1, To(vote, 0));
  }

  Step Ask(Driver& learner) { return a.Receive(2, To(learner.CatchUp(0), 0)); }
};

void Gap() {
  Desks desks;
  auto c = Driver::Create(kC, desks.third);
  const auto first = desks.Choose(desks.a.Submit("Alice"));
  const auto second = desks.Choose(desks.a.Submit(""));
  const auto third = desks.Choose(desks.a.BeginReadBarrier());
  const auto fourth = desks.Choose(desks.a.Submit("Bob"));
  (void)desks.a.Submit("Not chosen");

  assert(c.Receive(0, To(first, 2)).ready.size() == 1);
  assert(c.Receive(0, To(fourth, 2)).ready.empty());
  const auto before = desks.third.image;
  const auto reply = desks.Ask(c);
  assert(reply.outgoing.size() == 2);
  assert(To(reply, 2) == To(second, 2));
  assert(To(reply, 2, 1) == To(third, 2));

  // Lose slot two. Receiving the marker twice still leaves one gap.
  assert(c.Receive(0, To(reply, 2, 1)).ready.empty());
  assert(c.Receive(0, To(reply, 2, 1)).ready.empty());
  const auto retry = desks.Ask(c);
  assert(retry.outgoing.size() == 1);
  const auto learned = c.Receive(0, To(retry, 2));
  assert(learned.ready.size() == 3);
  assert(learned.ready.at(0).command == "");
  assert(learned.ready.at(1).barrier == third.ready.at(0).barrier);
  assert(learned.ready.at(2).command == "Bob");
  assert(desks.Ask(c).outgoing.empty());
  assert(desks.third.image == before && c.GetStatus().delivered == 4);

  Reject<std::invalid_argument>([&] { (void)c.CatchUp(2); });
  Reject<std::invalid_argument>([&] { (void)c.CatchUp(3); });
  Reject<std::logic_error>([&] { (void)desks.a.CatchUp(2); });
  assert(desks.b.Receive(2, To(c.CatchUp(1), 1)).outgoing.empty());
  assert(desks.a.GetStatus().phase == Phase::kLeader);
}

void Restart() {
  Desks desks;
  const auto firstFee = desks.a.Submit("Alice");
  const auto decision = desks.Choose(firstFee);
  const std::string receipts(65537, 'a');
  desks.a.SaveCheckpoint({1, receipts});
  const auto next = desks.a.Submit("Bob");
  const auto secondFee = desks.Choose(next);
  {
    auto c = Driver::Create(kC, desks.third);
    (void)c.Receive(0, To(firstFee, 2));
    (void)c.Receive(0, To(decision, 2));
    (void)c.Receive(0, To(next, 2));
    (void)c.Receive(0, To(secondFee, 2));
    assert(c.GetStatus().delivered == 2);
  }

  // The leader already sent every decision. C lost them both on restart.
  auto c = Driver::Reopen(kC, desks.third);
  assert(c.GetStatus().delivered == 0);
  const auto offer = desks.Ask(c);
  const auto first = c.Receive(0, To(offer, 2));
  const auto page = desks.a.Receive(2, To(first, 0));
  const auto second = c.Receive(0, To(page, 2));
  assert(c.Receive(0, To(page, 2)).outgoing.empty());
  assert(c.Receive(0, To(offer, 2)).outgoing.empty());

  // A replaces its checkpoint. C still gets the last byte of the old one.
  desks.a.SaveCheckpoint({2, "Alice and Bob"});
  const auto lost = desks.a.Receive(2, To(second, 0));
  const auto again = desks.a.Receive(2, To(c.Retry(), 0));
  assert(To(lost, 2) == To(again, 2));
  const auto copy = c.Receive(0, To(again, 2));
  assert(copy.restored.value().state == receipts && copy.restored->cut == 1);
  assert(copy.ready.empty() && copy.outgoing.empty());
  assert(c.GetStatus().phase == Phase::kFollower && c.GetStatus().promised == 1);
  Reject<std::logic_error>([&] { (void)c.Submit("Carol"); });

  // C still owns its second vote. A new request needs the newer pin.
  const auto disk = desks.third.image;
  const auto duplicate = c.Receive(0, To(next, 2));
  assert(duplicate.outgoing.size() == 1 && desks.third.image == disk);
  const auto fetch = c.Receive(0, To(desks.Ask(c), 2));
  const auto final = desks.a.Receive(2, To(fetch, 0));
  assert(!c.Receive(0, To(lost, 2)).restored);
  const auto newer = c.Receive(0, To(final, 2));
  assert(newer.restored.value().state == "Alice and Bob");
  assert(c.GetStatus().delivered == 2 && c.GetStatus().cut == 2);
}

// The checkpoint is on its way. Learn the next fee and save another vote
// before the page arrives. The new disk must include that later vote.
void InFlight() {
  Desks desks;
  auto c = Driver::Create(kC, desks.third);
  (void)desks.Choose(desks.a.Submit("Alice"));
  desks.a.SaveCheckpoint({1, "Alice"});
  const auto offer = desks.Ask(c);
  const auto fetch = c.Receive(0, To(offer, 2));
  const auto page = desks.a.Receive(2, To(fetch, 0));

  const auto decision = desks.Choose(desks.a.Submit("Bob"));
  assert(c.Receive(0, To(decision, 2)).ready.empty());
  const auto next = desks.a.Submit("Carol");
  (void)c.Receive(0, To(next, 2));
  const auto done = c.Receive(0, To(page, 2));
  assert(done.restored.value().state == "Alice" && done.ready.size() == 1);
  assert(done.ready.front().command == "Bob");
  assert(c.GetStatus().delivered == 2 && c.GetStatus().cut == 1);

  const auto disk = desks.third.image;
  assert(c.Receive(0, To(next, 2)).outgoing.size() == 1);
  assert(desks.third.image == disk);
}

void Superseded() {
  Desks desks;
  auto c = Driver::Create(kC, desks.third);
  (void)desks.Choose(desks.a.Submit("Alice"));
  desks.a.SaveCheckpoint({1, "saved"});
  const auto offer = desks.Ask(c);
  (void)c.CatchUp(1);
  assert(c.Receive(0, To(offer, 2)).outgoing.empty());

  const auto fetch = c.Receive(0, To(desks.Ask(c), 2));
  const auto late = desks.a.Receive(2, To(fetch, 0));
  const auto prepare = c.Prepare();
  Reject<std::logic_error>([&] { (void)c.CatchUp(0); });
  assert(!c.Receive(0, To(late, 2)).restored);
  assert(c.Receive(0, To(offer, 2)).outgoing.empty());
  assert(c.GetStatus().phase == Phase::kPreparing && c.GetStatus().cut == 0);
  const auto report = desks.b.Receive(2, To(prepare, 1));
  assert(!c.Receive(1, To(report, 2)).outgoing.empty());
  assert(c.GetStatus().phase == Phase::kLeader);
}

void FullLog() {
  Notebook first, second, third;
  auto a = Driver::Create({"fees", 0, kA.quorum}, first);
  auto b = Driver::Create({"fees", 1, kA.quorum}, second);
  auto c = Driver::Create({"fees", 2, kA.quorum}, third);
  const auto promise = b.Receive(0, To(a.Prepare(), 1));
  (void)a.Receive(1, To(promise, 0));
  for (Slot slot = 1; slot <= kSendWindow + 1; ++slot) {
    const auto proposal = a.Submit(std::to_string(slot));
    (void)a.Receive(1, To(b.Receive(0, To(proposal, 1)), 0));
  }

  const auto page = a.Receive(2, To(c.CatchUp(0), 0));
  assert(page.outgoing.size() == kSendWindow);
  for (const auto& packet : page.outgoing) {
    assert(packet.to == 2);
    assert(c.Receive(0, packet.bytes).ready.size() == 1);
  }
  const auto last = a.Receive(2, To(c.CatchUp(0), 0));
  assert(last.outgoing.size() == 1);
  assert(c.Receive(0, To(last, 2)).ready.at(0).slot == kSendWindow + 1);
}

}  // namespace
}  // namespace quorumkit::paxos::test

int main() {
  quorumkit::paxos::test::Gap();
  quorumkit::paxos::test::Restart();
  quorumkit::paxos::test::InFlight();
  quorumkit::paxos::test::Superseded();
  quorumkit::paxos::test::FullLog();
}
