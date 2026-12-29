#include <cassert>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "notebook.hpp"
#include "quorumkit/paxos/driver.hpp"

namespace {

using quorumkit::paxos::Driver;
using quorumkit::paxos::Journal;
using quorumkit::paxos::Options;
using quorumkit::paxos::Phase;
using quorumkit::paxos::Step;
using quorumkit::paxos::Stopped;
using quorumkit::paxos::test::Notebook;
using quorumkit::paxos::test::Reject;
using quorumkit::paxos::test::To;

void LostDecision() {
  Notebook first, second, third;
  const Options a{"file", 0, {3, 2, 2}};
  auto b = Driver::Create({"file", 1, a.quorum}, second);
  auto c = Driver::Create({"file", 2, a.quorum}, third);
  Step late;
  {
    auto leader = Driver::Create(a, first);
    const auto prepare = leader.Prepare();
    const auto promise = b.Receive(0, To(prepare, 1));
    assert(leader.Receive(1, To(promise, 0)).outgoing.empty());
    assert(leader.GetStatus().phase == Phase::kLeader);

    const auto result = leader.Submit("Steve");
    assert(result.submitted == 1 && result.ready.empty());
    late = b.Receive(0, To(result, 1));
    // Two disks have Steve. Nobody has heard that Steve won.
  }

  const auto prepare = c.Prepare();
  const auto promise = b.Receive(2, To(prepare, 1));
  const auto recovered = c.Receive(1, To(promise, 2));
  const auto ack = b.Receive(2, To(recovered, 1));
  const auto choice = c.Receive(1, To(ack, 2));
  assert(choice.ready.size() == 1 && choice.ready[0].command == "Steve");
  assert(c.Receive(1, To(ack, 2)).ready.empty());

  auto back = Driver::Reopen(a, first);
  assert(back.GetStatus().phase == Phase::kFollower);
  assert(back.Receive(1, To(late, 0)).ready.empty());
  const auto replay = back.Receive(2, To(c.Retry(), 0));
  assert(replay.ready.size() == 1 && replay.ready[0].command == "Steve");
  assert(back.Receive(2, To(choice, 0)).ready.empty());
  assert(back.Prepare().outgoing.size() == 2);
  assert(back.GetStatus().ballot == 4);
}

void HoleBeforeAChosenSlot() {
  Notebook first, second, third;
  auto a = Driver::Create({"file", 0, {3, 2, 2}}, first);
  auto b = Driver::Create({"file", 1, {3, 2, 2}}, second);
  auto c = Driver::Create({"file", 2, {3, 2, 2}}, third);

  const auto promise = b.Receive(0, To(a.Prepare(), 1));
  assert(a.Receive(1, To(promise, 0)).outgoing.empty());
  const auto lost = a.Submit("Shirley");
  const auto result = a.Submit("");
  const auto ack = b.Receive(0, To(result, 1));
  const auto decision = a.Receive(1, To(ack, 0));
  assert(result.submitted == 2 && decision.ready.empty());
  assert(c.Receive(0, To(decision, 2)).ready.empty());

  // C has no votes. B reports just the empty string at slot 2.
  // Fill the gap at 1 and keep B's command at 2.
  const auto takeover = b.Receive(2, To(c.Prepare(), 1));
  const auto recovered = c.Receive(1, To(takeover, 2));
  const auto second_ack = b.Receive(2, To(recovered, 1, 1));
  assert(c.Receive(1, To(second_ack, 2)).ready.empty());
  const auto first_ack = b.Receive(2, To(recovered, 1));
  const auto ready = c.Receive(1, To(first_ack, 2));
  assert(ready.ready.size() == 2);
  assert(ready.ready[0].slot == 1 && !ready.ready[0].command);
  assert(ready.ready[1].slot == 2 && ready.ready[1].command == "");
  assert(c.Submit("Steve").submitted == 3);

  const auto reject = b.Receive(0, To(lost, 1));
  assert(a.Receive(1, To(reject, 0)).ready.empty());
  assert(a.GetStatus().phase == Phase::kFollower);
}

// What did the empty command replace? Replay from Dave on each desk.
// A no-op skips the printer. An empty string still earns a receipt.
void CheckReceipts(const Step& step, bool save_shirley) {
  std::string name = "Dave";
  std::vector<std::string> receipts;
  for (const auto& entry : step.ready) {
    if (entry.command) {
      receipts.push_back(std::exchange(name, *entry.command));
    }
  }

  assert(name.empty());
  if (save_shirley) {
    assert((receipts == std::vector<std::string>{"Dave", "Shirley"}));
  } else {
    assert(receipts == std::vector<std::string>{"Dave"});
  }
}

// The two-slot search puts B's restart on either side of its first
// vote. In both runs B has heard about slot 2 before it loses power.
void RestartBehindAHole(bool save_shirley) {
  Notebook first, second, third;
  const Options middle{"file", 1, {3, 2, 2}};
  auto a = Driver::Create({"file", 0, middle.quorum}, first);
  auto c = Driver::Create({"file", 2, middle.quorum}, third);
  Step shirley, takeover;
  {
    auto b = Driver::Create(middle, second);
    const auto promise = b.Receive(0, To(a.Prepare(), 1));
    assert(a.Receive(1, To(promise, 0)).outgoing.empty());
    shirley = a.Submit("Shirley");
    const auto ack = b.Receive(0, To(a.Submit(""), 1));
    const auto second_slot = a.Receive(1, To(ack, 0));
    assert(b.Receive(0, To(second_slot, 1)).ready.empty());
    assert(c.Receive(0, To(second_slot, 2)).ready.empty());

    takeover = c.Prepare();
    if (save_shirley) {
      const auto first_ack = b.Receive(0, To(shirley, 1));
      const auto decision = a.Receive(1, To(first_ack, 0));
      assert(b.Receive(0, To(decision, 1)).ready.size() == 2);
    }
  }

  auto b = Driver::Reopen(middle, second);
  assert(b.GetStatus().delivered == 0);
  const auto promise = b.Receive(2, To(takeover, 1));
  const auto votes = c.Receive(1, To(promise, 2));
  if (!save_shirley) {
    const auto reject = b.Receive(0, To(shirley, 1));
    assert(a.Receive(1, To(reject, 0)).ready.empty());
    assert(a.GetStatus().phase == Phase::kFollower);
  }

  const auto second_ack = b.Receive(2, To(votes, 1, 1));
  assert(c.Receive(1, To(second_ack, 2)).ready.empty());
  const auto first_ack = b.Receive(2, To(votes, 1));
  const auto learned = c.Receive(1, To(first_ack, 2));
  assert(learned.ready.size() == 2);

  // Lose C's first announcements. Deliver the retry in reverse order.
  const auto retry = c.Retry();
  assert(b.Receive(2, To(retry, 1, 1)).ready.empty());
  const auto replay = b.Receive(2, To(retry, 1));
  for (const auto* step : {&learned, &replay}) {
    assert(step->ready.size() == 2);
    const auto& first_slot = step->ready[0];
    assert(first_slot.slot == 1 && !first_slot.barrier);
    if (save_shirley) {
      assert(first_slot.command == "Shirley");
    } else {
      assert(!first_slot.command);
    }
    assert(step->ready[1].slot == 2 && step->ready[1].command == "");
    CheckReceipts(*step, save_shirley);
  }
}

// A loses its prepare reply for ballot 1. B prepares ballot 2 and votes
// alone for Shirley. When A tries again, which replies count at ballot 4?
void LatePromise() {
  Notebook first, second, third;
  const Options a{"file", 0, {3, 2, 2}};
  const Options b{"file", 1, a.quorum};
  auto c = Driver::Create({"file", 2, a.quorum}, third);
  Step stale;
  {
    auto leader = Driver::Create(a, first);
    stale = c.Receive(0, To(leader.Prepare(), 2));
  }

  Step pending;
  {
    auto other = Driver::Create(b, second);
    const auto answer = c.Receive(1, To(other.Prepare(), 2));
    assert(other.Receive(2, To(answer, 1)).outgoing.empty());
    const auto choice = other.Submit("Shirley");
    assert(choice.ready.empty());

    auto back = Driver::Reopen(a, first);
    const auto prepare = back.Prepare();
    assert(back.GetStatus().ballot == 4);
    assert(back.Receive(2, To(stale, 0)).outgoing.empty());
    assert(back.GetStatus().phase == Phase::kPreparing);

    const auto late = other.Receive(0, To(prepare, 1));
    const auto fresh = c.Receive(0, To(prepare, 2));
    assert(back.Receive(2, To(fresh, 0)).outgoing.empty());
    assert(back.GetStatus().phase == Phase::kLeader);
    assert(back.Receive(1, To(late, 0)).outgoing.empty());
    pending = back.Submit("Steve");
    assert(pending.submitted == 1);
    assert(other.Receive(0, To(pending, 1)).outgoing.size() == 1);
  }

  // B can answer the duplicate after restart. A is still down. C must
  // recover Steve from B, even if neither acknowledgment reached A.
  auto voter = Driver::Reopen(b, second);
  assert(voter.Receive(0, To(pending, 1)).outgoing.size() == 1);
  const auto promise = voter.Receive(2, To(c.Prepare(), 1));
  const auto copies = c.Receive(1, To(promise, 2));
  const auto ack = voter.Receive(2, To(copies, 1));
  const auto recovered = c.Receive(1, To(ack, 2));
  assert(recovered.ready.size() == 1 && recovered.ready[0].command == "Steve");
}

// Two promises open a ballot. Three matching votes choose the command.
// What if B's answer to the first ballot arrives during the fifth?
void LateAcceptance() {
  Notebook first, second, third, fourth;
  const Options owner{"file", 0, {4, 2, 3}};
  auto b = Driver::Create({"file", 1, owner.quorum}, second);
  auto c = Driver::Create({"file", 2, owner.quorum}, third);
  auto d = Driver::Create({"file", 3, owner.quorum}, fourth);

  Step late;
  {
    auto a = Driver::Create(owner, first);
    const auto promise = b.Receive(0, To(a.Prepare(), 1));
    assert(a.Receive(1, To(promise, 0)).outgoing.empty());
    late = b.Receive(0, To(a.Submit("Shirley"), 1));
  }

  // C and D have never heard of Shirley. C votes for Steve at ballot 3.
  const auto promise = d.Receive(2, To(c.Prepare(), 3));
  assert(c.Receive(3, To(promise, 2)).outgoing.empty());
  assert(c.Submit("Steve").submitted == 1);

  auto a = Driver::Reopen(owner, first);
  const auto report = c.Receive(0, To(a.Prepare(), 2));
  const auto takeover = a.Receive(2, To(report, 0));
  assert(a.GetStatus().ballot == 5);

  // Only A and D have voted in ballot 5. B's answer names slot 1 too.
  const auto fresh = d.Receive(0, To(takeover, 3));
  assert(a.Receive(3, To(fresh, 0)).ready.empty());
  assert(a.Receive(3, To(fresh, 0)).ready.empty());
  assert(a.Receive(1, To(late, 0)).ready.empty());

  const auto last = c.Receive(0, To(takeover, 2));
  const auto result = a.Receive(2, To(last, 0));
  assert(result.ready.size() == 1 && result.ready[0].command == "Steve");
}

void FlexibleQuorums() {
  Notebook first, second, third, fourth;
  const quorumkit_paxos_configuration quorum{5, 4, 2};
  auto a = Driver::Create({"file", 0, quorum}, first);
  auto b = Driver::Create({"file", 1, quorum}, second);
  auto c = Driver::Create({"file", 2, quorum}, third);
  auto d = Driver::Create({"file", 3, quorum}, fourth);

  const auto prepare = a.Prepare();
  const auto promise = b.Receive(0, To(prepare, 1));
  assert(a.Receive(1, To(promise, 0)).outgoing.empty());
  assert(a.Receive(1, To(promise, 0)).outgoing.empty());
  assert(a.Receive(2, To(c.Receive(0, To(prepare, 2)), 0)).outgoing.empty());
  assert(a.GetStatus().phase == Phase::kPreparing);
  assert(a.Receive(3, To(d.Receive(0, To(prepare, 3)), 0)).outgoing.empty());

  // C, D and E can now go offline. A and B can still choose new commands.
  for (const auto* name : {"Alice", "Bob"}) {
    const auto accept = a.Submit(name);
    const auto ack = b.Receive(0, To(accept, 1));
    const auto chosen = a.Receive(1, To(ack, 0));
    assert(chosen.ready.size() == 1 && chosen.ready.front().command == name);
  }
}

void FailedWrite(bool after) {
  Notebook disk;
  const Options options{"file", 0, {1, 1, 1}};
  {
    auto a = Driver::Create(options, disk);
    assert(a.Prepare().outgoing.empty());
    disk.publish = [&](Journal::Update update) {
      Reject<Stopped>([&] { (void)a.Retry(); });
      if (after) {
        disk.Commit(std::move(update));
      }
      throw std::runtime_error("Power cut");
    };
    Reject<std::runtime_error>([&] { (void)a.Submit("Steve"); });
    Reject<Stopped>([&] { (void)a.Retry(); });
    Reject<Stopped>([&] { (void)a.GetStatus(); });
    Reject<Stopped>([&] { (void)a.Submit("Shirley"); });
    Reject<Stopped>([&] { (void)a.Receive(0, ""); });
    Reject<Stopped>([&] { (void)a.Prepare(); });
    disk.publish = {};
  }

  auto back = Driver::Reopen(options, disk);
  const auto replay = back.Prepare();
  assert(back.GetStatus().ballot == 2);
  assert(replay.ready.size() == (after ? 1 : 0));
  if (after) {
    assert(replay.ready.front().command == "Steve");
  }
}

void CheckIdentity() {
  Notebook first, second;
  const Options options{"file", 0, {3, 2, 2}};
  Reject<std::runtime_error>([&] { (void)Driver::Reopen(options, first); });
  {
    auto a = Driver::Create(options, first);
    Reject<std::logic_error>([&] { (void)Driver::Reopen(options, first); });
    assert(a.GetStatus().promised == 0);
  }
  Reject<std::logic_error>([&] { (void)Driver::Create(options, first); });

  auto a = Driver::Reopen(options, first);
  auto b = Driver::Create({"file", 1, options.quorum}, second);
  const auto initial = second.image;
  const auto prepare = a.Prepare();
  const auto& packet = To(prepare, 1);
  assert(b.Receive(2, packet).outgoing.empty());
  assert(b.Receive(0, packet + "extra").outgoing.empty());
  for (size_t n = 0; n < packet.size(); ++n) {
    assert(b.Receive(0, packet.substr(0, n)).outgoing.empty());
  }
  assert(second.image == initial);

  for (const Options& other :
       {Options{"file", 1, options.quorum}, Options{"fees", 0, options.quorum}, Options{"file", 0, {3, 3, 1}}}) {
    Notebook copy;
    copy.image = first.image;
    Reject<std::runtime_error>([&] { (void)Driver::Reopen(other, copy); });
    assert(copy.image == first.image);
  }
}

}  // namespace

int main() {
  LostDecision();
  HoleBeforeAChosenSlot();
  RestartBehindAHole(false);
  RestartBehindAHole(true);
  LatePromise();
  LateAcceptance();
  FlexibleQuorums();
  FailedWrite(false);
  FailedWrite(true);
  CheckIdentity();
}
