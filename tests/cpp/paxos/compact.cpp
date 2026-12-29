#include <cassert>
#include <stdexcept>
#include <string>

#include "notebook.hpp"
#include "quorumkit/paxos/driver.hpp"

namespace quorumkit::paxos::test {
namespace {

// A and B record Alice's fee and erase their votes. The ferry office C
// missed the fee. Can Bob get slot one? Give C the empty vote table
// and lose the first reply carrying Alice's receipt. See Compact.select
// and Paxos Made Moderately Complex, section 4.2.
const Options kA{"fees", 0, {3, 2, 2}, "till/1"};
const Options kB{"fees", 1, kA.quorum, "till/1"};
const Options kC{"fees", 2, kA.quorum, "till/1"};
const std::string kReceipt = "Alice/1:Steve";

struct Drawing {
  Notebook first, second, third;
  Driver a = Driver::Create(kA, first);
  Driver b = Driver::Create(kB, second);
  Driver c = Driver::Create(kC, third);
  Step proposal, chosen;

  Drawing() {
    const auto promise = b.Receive(0, To(a.Prepare(), 1));
    (void)a.Receive(1, To(promise, 0));
    proposal = a.Submit(kReceipt);
    chosen = Choose(proposal);
    assert(chosen.ready.at(0).command == kReceipt);
  }

  Step Choose(const Step& proposal) {
    const auto vote = b.Receive(0, To(proposal, 1));
    auto decision = a.Receive(1, To(vote, 0));
    const auto learned = b.Receive(0, To(decision, 1));
    assert(learned.ready.at(0).slot == decision.ready.at(0).slot);
    return decision;
  }

  Step AskB() {
    const auto reply = b.Receive(2, To(c.Prepare(), 1));
    return c.Receive(1, To(reply, 2));
  }

  void Closed() {
    a.SaveCheckpoint({1, kReceipt});
    b.SaveCheckpoint({1, kReceipt});
    assert(a.Retry().outgoing.empty());

    // Even a duplicate from the original ballot gets no fresh vote.
    const auto before = second.image;
    assert(b.Receive(0, To(proposal, 1)).outgoing.empty());
    assert(b.Receive(0, To(chosen, 1)).ready.empty());
    assert(second.image == before);

    const auto request = AskB();
    assert(request.outgoing.size() == 1 && c.GetStatus().phase == Phase::kPreparing);
    Reject<std::logic_error>([&] { (void)c.Submit("Bob"); });
    Reject<std::logic_error>([&] { (void)c.BeginReadBarrier(); });

    (void)b.Receive(2, To(request, 1));
    const auto retry = c.Retry();
    assert(To(retry, 1) == To(request, 1));
    const auto page = b.Receive(2, To(retry, 1));
    const auto restored = c.Receive(1, To(page, 2));
    assert(restored.ready.empty() && restored.restored.value().state == kReceipt);
    assert(c.GetStatus().cut == 1 && c.GetStatus().delivered == 1);
    assert(!c.Receive(1, To(page, 2)).restored);
    assert(c.Submit("Bob").submitted == 2);
  }

  void PinnedSuffix() {
    const auto mark = a.BeginReadBarrier();
    const auto read = Choose(mark);
    const std::string state = kReceipt + std::string(65536, '\0');
    b.SaveCheckpoint({1, state});
    a.SaveCheckpoint({2, state});

    // C hears about the marker first. A hole still separates C from Alice.
    assert(c.Receive(0, To(read, 2)).ready.empty());
    Reject<std::invalid_argument>([&] { c.SaveCheckpoint({2, state}); });

    const auto prepare = c.Prepare();
    const auto earlier = b.Receive(2, To(prepare, 1));
    const auto later = a.Receive(2, To(prepare, 0));
    const auto fetch = c.Receive(1, To(earlier, 2));
    const auto start = b.Receive(2, To(fetch, 1));
    const auto next = c.Receive(1, To(start, 2));
    b.SaveCheckpoint({2, state});

    // The first quorum is frozen. A's later cut and B's replacement
    // cannot change which bytes C asks for or which marker C reissues.
    assert(c.Receive(0, To(later, 2)).outgoing.empty());
    assert(c.Receive(1, To(start, 2)).outgoing.empty());
    assert(To(c.Retry(), 1) == To(next, 1));
    const auto end = b.Receive(2, To(next, 1));
    const auto recovered = c.Receive(1, To(end, 2));
    assert(recovered.restored.value().cut == 1 && recovered.restored->state == state);
    assert(recovered.ready.size() == 1 && recovered.ready.front().barrier == mark.started_read);
    assert(recovered.outgoing.size() == 2 && c.Submit("Bob").submitted == 3);
  }

  void OtherSource() {
    a.SaveCheckpoint({1, kReceipt});
    b.SaveCheckpoint({1, kReceipt});
    const auto abandoned = b.Receive(2, To(AskB(), 1));

    const auto prepare = c.Prepare();
    const auto reply = a.Receive(2, To(prepare, 0));
    const auto request = c.Receive(0, To(reply, 2));
    assert(!c.Receive(1, To(abandoned, 2)).restored);
    assert(c.GetStatus().phase == Phase::kPreparing);
    const auto page = a.Receive(2, To(request, 0));
    assert(c.Receive(0, To(page, 2)).restored.value().state == kReceipt);
    assert(c.GetStatus().promised == 6);
  }

  void Preempted() {
    b.SaveCheckpoint({1, kReceipt});
    const auto page = b.Receive(2, To(AskB(), 1));
    const auto higher = b.Prepare();
    (void)c.Receive(1, To(higher, 2));
    const auto promised = third.image;

    assert(!c.Receive(1, To(page, 2)).restored);
    assert(c.GetStatus().phase == Phase::kFollower && c.GetStatus().promised == 5);
    assert(!c.GetCheckpoint() && c.Retry().outgoing.empty() && third.image == promised);
  }

  // C's row has cut zero. By the time B answers, C has already
  // saved the receipt that B offers to send.
  void CatchUpDuringPrepare() {
    b.SaveCheckpoint({1, kReceipt});
    const auto reply = b.Receive(2, To(c.Prepare(), 1));

    assert(c.Receive(0, To(chosen, 2)).ready.at(0).slot == 1);
    c.SaveCheckpoint({1, kReceipt});

    assert(c.Receive(1, To(reply, 2)).outgoing.empty());
    assert(c.Submit("Bob").submitted == 2);
  }

  void CatchUpDuringCopy() {
    const auto next = Choose(a.Submit("Bob"));
    b.SaveCheckpoint({1, kReceipt});
    const auto page = b.Receive(2, To(AskB(), 1));

    assert(c.Receive(0, To(chosen, 2)).ready.at(0).slot == 1);
    assert(c.Receive(0, To(next, 2)).ready.at(0).slot == 2);
    c.SaveCheckpoint({2, "Alice and Bob"});

    const auto ready = c.Receive(1, To(page, 2));
    assert(!ready.restored && ready.ready.empty() && ready.outgoing.empty());
    assert(c.GetCheckpoint().value().state == "Alice and Bob");
    assert(c.Submit("Carol").submitted == 3);
  }
};

// C needs both replies. B sends the first one with a cut at two.
// A replies last. Does C want A's copy or B's?
void FetchGreatest(bool tied) {
  const quorumkit_paxos_configuration quorum{3, 3, 2};
  Notebook first, second, third;
  auto a = Driver::Create({"fees", 0, quorum, "till/1"}, first);
  auto b = Driver::Create({"fees", 1, quorum, "till/1"}, second);
  auto c = Driver::Create({"fees", 2, quorum, "till/1"}, third);

  const auto prepare = a.Prepare();
  (void)a.Receive(1, To(b.Receive(0, To(prepare, 1)), 0));
  (void)a.Receive(2, To(c.Receive(0, To(prepare, 2)), 0));

  for (const auto* name : {"Alice", "Bob"}) {
    const auto proposal = a.Submit(name);
    const auto result = a.Receive(1, To(b.Receive(0, To(proposal, 1)), 0));
    assert(b.Receive(0, To(result, 1)).ready.at(0).command == name);
  }

  const Checkpoint both{2, "Alice and Bob"};
  a.SaveCheckpoint(tied ? both : Checkpoint{1, "Alice"});
  b.SaveCheckpoint(both);

  const auto ask = [&] {
    const auto next = c.Prepare();
    assert(c.Receive(1, To(b.Receive(2, To(next, 1)), 2)).outgoing.empty());
    return c.Receive(0, To(a.Receive(2, To(next, 0)), 2));
  };

  const auto fetch = ask();
  assert(fetch.outgoing.size() == 1);
  const Peer source = tied ? 0 : 1;
  const auto page = (tied ? a : b).Receive(2, To(fetch, source));
  const auto done = c.Receive(source, To(page, 2));
  assert(done.restored.value().cut == 2 && done.restored->state == both.state);
  assert(done.ready.empty() && done.outgoing.empty());

  // C now has the whole fee book. The next prepare needs no download.
  assert(ask().outgoing.empty());
  assert(c.Submit("Carol").submitted == 3);
}

}  // namespace
}  // namespace quorumkit::paxos::test

int main() {
  using quorumkit::paxos::test::Drawing;
  using quorumkit::paxos::test::FetchGreatest;

  FetchGreatest(false);
  FetchGreatest(true);

  Drawing().Closed();
  Drawing().PinnedSuffix();
  Drawing().OtherSource();
  Drawing().Preempted();
  Drawing().CatchUpDuringPrepare();
  Drawing().CatchUpDuringCopy();
}
