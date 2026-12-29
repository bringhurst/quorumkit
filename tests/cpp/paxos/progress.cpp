#include <cassert>
#include <cstdint>
#include <string>

#include "notebook.hpp"
#include "records.hpp"

namespace quorumkit::paxos::test {
namespace {

// C missed three consecutive decisions. A has heard back about every
// other slot. Should the next retry depend on the price of the first
// hundred corrections? Account for every packet, including the destination.
void Gap() {
  const Options first{"file", 0, {3, 2, 2}};
  const Options last{"file", 2, first.quorum};
  Notebook left, middle, right;
  auto a = Driver::Create(first, left);
  auto b = Driver::Create({"file", 1, first.quorum}, middle);
  const auto report = b.Receive(0, To(a.Prepare(), 1));
  (void)a.Receive(1, To(report, 0));

  {
    auto c = Driver::Create(last, right);
    for (Slot slot = 1; slot <= 300; ++slot) {
      const auto proposal = a.Submit(std::to_string(slot));
      const auto vote = b.Receive(0, To(proposal, 1));
      const auto decision = a.Receive(1, To(vote, 0));
      const auto received = b.Receive(0, To(decision, 1));
      (void)a.Receive(1, To(received, 0));
      if (slot < 100 || slot > 102) {
        const auto reply = c.Receive(0, To(decision, 2));
        (void)a.Receive(2, To(reply, 0));
      }
    }

    assert(c.GetStatus().delivered == 99);
    const auto retry = a.Retry();
    assert(!retry.more && retry.outgoing.size() == 3);
    for (size_t i = 0; i < 3; ++i) {
      const auto& packet = retry.outgoing.at(i);
      assert(packet.to == 2);
      const auto decision = DecodeMessage(last, 0, packet.bytes).value();
      assert(decision.kind == Kind::kDecision && decision.slot == 100 + i);
    }

    const auto firstReply = c.Receive(0, To(retry, 2));
    const auto lastReply = c.Receive(0, To(retry, 2, 2));
    (void)a.Receive(2, To(lastReply, 0));
    (void)a.Receive(2, To(firstReply, 0));
    (void)a.Receive(2, To(lastReply, 0));
    assert(a.Receive(1, To(firstReply, 0)).outgoing.empty());
    const auto gap = a.Retry();
    assert(gap.outgoing.size() == 1 && To(gap, 2) == To(retry, 2, 1));

    const auto done = c.Receive(0, To(gap, 2));
    assert(done.ready.size() == 200 && done.ready.back().slot == 300);
    (void)a.Receive(2, To(done, 0));
    assert(a.Retry().outgoing.empty());
  }

  // Losing all of C's decisions after acknowledging them does not
  // require a new election. Recover the log in two pulls.
  auto back = Driver::Reopen(last, right);
  for (size_t count : {256, 44}) {
    const auto decisions = a.Receive(2, To(back.CatchUp(0), 0));
    assert(decisions.outgoing.size() == count);
    for (const auto& packet : decisions.outgoing) {
      const auto reply = back.Receive(0, packet.bytes);
      (void)a.Receive(2, To(reply, 0));
    }
  }
  assert(back.GetStatus().delivered == 300 && a.Retry().outgoing.empty());
}

// A needs three votes. B has voted. C's report about receiving a
// decision cannot take the place of a vote. Once C votes, even B needs
// to hear that Steve won. A late vote cannot acknowledge the decision.
void Evidence() {
  const Options first{"file", 0, {3, 1, 3}, "name/1"};
  const Options second{"file", 1, first.quorum, "name/1"};
  const Options third{"file", 2, first.quorum, "name/1"};
  Notebook left, middle, right;
  auto a = Driver::Create(first, left);
  auto b = Driver::Create(second, middle);
  auto c = Driver::Create(third, right);
  (void)a.Prepare();
  const auto proposal = a.Submit("Steve");
  const auto vote = b.Receive(0, To(proposal, 1));
  assert(a.Receive(1, To(vote, 0)).ready.empty());
  const auto early = EncodeMessage(third, {Kind::kReceived, 1, 1}, "name/1");
  assert(a.Receive(2, early).ready.empty());
  const auto retry = a.Retry();
  assert(retry.outgoing.size() == 1 && To(retry, 2) == To(proposal, 2));

  const auto other = c.Receive(0, To(retry, 2));
  const auto chosen = a.Receive(2, To(other, 0));
  assert(chosen.ready.at(0).command == "Steve");
  (void)a.Receive(1, To(vote, 0));
  assert(a.Retry().outgoing.size() == 2);
  const auto seen = b.Receive(0, To(chosen, 1));
  assert(!DecodeMessage(third, 1, To(seen, 0), "name/1"));
  assert(a.Receive(2, To(seen, 0)).outgoing.empty());
  assert(a.Retry().outgoing.size() == 2);
  (void)a.Receive(1, To(seen, 0));
  assert(a.Retry().outgoing.size() == 1);

  const auto prepare = a.Prepare();
  (void)b.Receive(0, To(prepare, 1));
  (void)c.Receive(0, To(prepare, 2));
  (void)a.Receive(1, To(b.Receive(0, To(prepare, 1, 1)), 0));
  (void)a.Receive(2, To(c.Receive(0, To(prepare, 2, 1)), 0));
  (void)a.Receive(1, To(seen, 0));
  const auto current = a.Retry();
  assert(current.outgoing.size() == 2);
  assert(DecodeMessage(second, 0, To(current, 1), "name/1").value().kind == Kind::kDecision);
  a.SaveCheckpoint({1, "Steve"});
  assert(a.Retry().outgoing.empty());
}

// Give A all 63 destinations and the largest legal command, group and
// format names. The byte limit should end each batch before the slot limit.
void Budget() {
  const Options first{std::string(kMaxGroupBytes, 'g'), 0, {64, 1, 64}, std::string(kMaxFormatBytes, 'f')};
  constexpr Slot kCommands = 31;
  Notebook disk;
  auto leader = Driver::Create(first, disk);
  (void)leader.Prepare();
  for (Slot slot = 1; slot <= kCommands; ++slot) {
    (void)leader.Submit(std::string(kMaxCommandBytes, 's'));
  }

  // Start from saved votes. Count the first recovery batch too.
  auto step = leader.Prepare();
  assert(step.more);
  Slot next = 1;
  for (;;) {
    size_t bytes = 0;
    Peer expected = 1;
    for (const auto& packet : step.outgoing) {
      auto voter = first;
      voter.peer = packet.to;
      const auto message = DecodeMessage(voter, 0, packet.bytes, *first.checkpoint_format).value();
      if (message.kind == Kind::kPrepare) {
        continue;
      }
      assert(message.kind == Kind::kAccept && message.slot == next);
      assert(packet.to == expected);
      bytes += packet.bytes.size();
      if (++expected == 64) {
        expected = 1;
        ++next;
      }
    }
    assert(expected == 1 && bytes > 0 && bytes <= kRetryBytes);
    if (!step.more) {
      break;
    }
    step = leader.Retry();
  }
  assert(next == kCommands + 1);
}

}  // namespace
}  // namespace quorumkit::paxos::test

int main() {
  quorumkit::paxos::test::Gap();
  quorumkit::paxos::test::Evidence();
  quorumkit::paxos::test::Budget();
}
