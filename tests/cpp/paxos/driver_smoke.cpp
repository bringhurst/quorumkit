#include <cassert>
#include <stdexcept>
#include <string>
#include <utility>

#include "quorumkit/paxos/driver.hpp"

namespace {

using quorumkit::paxos::Driver;
using quorumkit::paxos::Options;
using quorumkit::paxos::Peer;
using quorumkit::paxos::Phase;
using quorumkit::paxos::Step;

Driver::Save Store(std::string& disk) {
  return [&](std::string image) { disk = std::move(image); };
}

// Hold onto a Step to duplicate a packet or deliver it after a crash.
const std::string& To(const Step& step, Peer peer, unsigned skip = 0) {
  for (const auto& packet : step.outgoing) {
    if (packet.to == peer && skip-- == 0) {
      return packet.bytes;
    }
  }
  throw std::logic_error("Missing packet");
}

void LostDecision() {
  std::string first, second, third;
  const Options a{"moon", 0, {3, 2, 2}};
  Driver b({"moon", 1, a.quorum}, Store(second));
  Driver c({"moon", 2, a.quorum}, Store(third));
  Step late;
  {
    Driver leader(a, Store(first));
    const auto prepare = leader.Prepare();
    const auto promise = b.Receive(0, To(prepare, 1));
    assert(leader.Receive(1, To(promise, 0)).outgoing.empty());
    assert(leader.GetStatus().phase == Phase::kLeader);

    const auto sale = leader.Submit("Steve");
    assert(sale.submitted == 1 && sale.ready.empty());
    late = b.Receive(0, To(sale, 1));
    // Two disks have Steve. Nobody has heard that Steve won.
  }

  const auto prepare = c.Prepare();
  const auto promise = b.Receive(2, To(prepare, 1));
  const auto recovered = c.Receive(1, To(promise, 2));
  const auto ack = b.Receive(2, To(recovered, 1));
  const auto choice = c.Receive(1, To(ack, 2));
  assert(choice.ready.size() == 1 && choice.ready[0].command == "Steve");
  assert(c.Receive(1, To(ack, 2)).ready.empty());

  Driver back(a, Store(first), first);
  assert(back.GetStatus().phase == Phase::kFollower);
  assert(back.Receive(1, To(late, 0)).ready.empty());
  const auto replay = back.Receive(2, To(c.Retry(), 0));
  assert(replay.ready.size() == 1 && replay.ready[0].command == "Steve");
  assert(back.Receive(2, To(choice, 0)).ready.empty());
  assert(back.Prepare().outgoing.size() == 2);
  assert(back.GetStatus().ballot == 4);
}

void HoleBeforeAChosenSlot() {
  std::string first, second, third;
  Driver a({"moon", 0, {3, 2, 2}}, Store(first));
  Driver b({"moon", 1, {3, 2, 2}}, Store(second));
  Driver c({"moon", 2, {3, 2, 2}}, Store(third));

  const auto promise = b.Receive(0, To(a.Prepare(), 1));
  assert(a.Receive(1, To(promise, 0)).outgoing.empty());
  const auto lost = a.Submit("Shirley");
  const auto sale = a.Submit("");
  const auto ack = b.Receive(0, To(sale, 1));
  const auto decision = a.Receive(1, To(ack, 0));
  assert(sale.submitted == 2 && decision.ready.empty());
  assert(c.Receive(0, To(decision, 2)).ready.empty());

  // C and B report a hole at 1 and an empty string at 2. Recover both.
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

// A loses its prepare reply for ballot 1. B prepares ballot 2 and votes
// alone for Shirley. When A tries again, which replies count at ballot 4?
void LatePromise() {
  std::string first, second, third;
  const Options a{"moon", 0, {3, 2, 2}};
  const Options b{"moon", 1, a.quorum};
  Driver c({"moon", 2, a.quorum}, Store(third));
  Step stale;
  {
    Driver leader(a, Store(first));
    stale = c.Receive(0, To(leader.Prepare(), 2));
  }

  Step pending;
  {
    Driver other(b, Store(second));
    const auto answer = c.Receive(1, To(other.Prepare(), 2));
    assert(other.Receive(2, To(answer, 1)).outgoing.empty());
    const auto choice = other.Submit("Shirley");
    assert(choice.ready.empty());

    Driver back(a, Store(first), first);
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
  Driver voter(b, Store(second), second);
  assert(voter.Receive(0, To(pending, 1)).outgoing.size() == 1);
  const auto promise = voter.Receive(2, To(c.Prepare(), 1));
  const auto copies = c.Receive(1, To(promise, 2));
  const auto ack = voter.Receive(2, To(copies, 1));
  const auto recovered = c.Receive(1, To(ack, 2));
  assert(recovered.ready.size() == 1 && recovered.ready[0].command == "Steve");
}

void FlexibleQuorums() {
  std::string first, second, third, fourth;
  const quorumkit_paxos_configuration quorum{5, 4, 2};
  Driver a({"moon", 0, quorum}, Store(first));
  Driver b({"moon", 1, quorum}, Store(second));
  Driver c({"moon", 2, quorum}, Store(third));
  Driver d({"moon", 3, quorum}, Store(fourth));

  const auto prepare = a.Prepare();
  const auto promise = b.Receive(0, To(prepare, 1));
  assert(a.Receive(1, To(promise, 0)).outgoing.empty());
  assert(a.Receive(1, To(promise, 0)).outgoing.empty());
  assert(a.Receive(2, To(c.Receive(0, To(prepare, 2)), 0)).outgoing.empty());
  assert(a.GetStatus().phase == Phase::kPreparing);
  assert(a.Receive(3, To(d.Receive(0, To(prepare, 3)), 0)).outgoing.empty());

  // C, D and E can now go offline. A and B can still choose new commands.
  for (const auto* name : {"Ada", "Bo"}) {
    const auto accept = a.Submit(name);
    const auto ack = b.Receive(0, To(accept, 1));
    const auto chosen = a.Receive(1, To(ack, 0));
    assert(chosen.ready.size() == 1 && chosen.ready.front().command == name);
  }
}

void FailedWrite(bool after) {
  std::string disk;
  const Options options{"moon", 0, {1, 1, 1}};
  bool failing = false;
  Driver a(options, [&](std::string image) {
    if (!failing || after) {
      disk = std::move(image);
    }
    if (failing) {
      throw std::runtime_error("Power cut");
    }
  });
  assert(a.Prepare().outgoing.empty());

  failing = true;
  try {
    (void)a.Submit("Steve");
    assert(false);
  } catch (const std::runtime_error&) {
  }
  try {
    (void)a.Retry();
    assert(false);
  } catch (const std::logic_error&) {
  }

  Driver back(options, Store(disk), disk);
  const auto replay = back.Prepare();
  assert(back.GetStatus().ballot == 2);
  assert(replay.ready.size() == (after ? 1 : 0));
  if (after) {
    assert(replay.ready.front().command == "Steve");
  }
}

void CheckIdentity() {
  std::string first, second;
  const Options options{"moon", 0, {3, 2, 2}};
  Driver a(options, Store(first));
  Driver b({"moon", 1, options.quorum}, Store(second));
  const auto prepare = a.Prepare();
  const auto& packet = To(prepare, 1);
  assert(b.Receive(2, packet).outgoing.empty());
  assert(b.Receive(0, packet + "extra").outgoing.empty());
  for (size_t n = 0; n < packet.size(); ++n) {
    assert(b.Receive(0, packet.substr(0, n)).outgoing.empty());
  }
  assert(second.empty());

  for (const Options& other :
       {Options{"moon", 1, options.quorum}, Options{"sun", 0, options.quorum}, Options{"moon", 0, {3, 3, 1}}}) {
    try {
      Driver wrong(other, Store(second), first);
      assert(false);
    } catch (const std::runtime_error&) {
    }
  }
}

}  // namespace

int main() {
  LostDecision();
  HoleBeforeAChosenSlot();
  LatePromise();
  FlexibleQuorums();
  FailedWrite(false);
  FailedWrite(true);
  CheckIdentity();
}
