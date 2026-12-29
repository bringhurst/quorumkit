#include <cassert>

#include "notebook.hpp"
#include "quorumkit/paxos/driver.hpp"

namespace quorumkit::paxos::test {
namespace {

// B and C save Steve while A is cut off. Can A still answer a fresh
// read? Let A mark the slot that B has already used. A must wait for
// another vote. That is exactly the vote it cannot get.
const Options kA{"file", 0, {3, 2, 2}};
const Options kB{"file", 1, {3, 2, 2}};
const Options kC{"file", 2, {3, 2, 2}};

void OpenEmptyBallot(Driver& owner, Peer from, Driver& voter, Peer to) {
  const auto promise = voter.Receive(from, To(owner.Prepare(), to));
  const auto step = owner.Receive(to, To(promise, from));
  assert(step.outgoing.empty() && owner.GetStatus().phase == Phase::kLeader);
}

void OldLeader() {
  Notebook first, second, third;
  auto a = Driver::Create(kA, first);
  auto b = Driver::Create(kB, second);
  auto c = Driver::Create(kC, third);
  OpenEmptyBallot(a, 0, b, 1);
  OpenEmptyBallot(b, 1, c, 2);

  const auto proposal = b.Submit("Steve");
  const auto reply = c.Receive(1, To(proposal, 2));
  const auto choice = b.Receive(2, To(reply, 1));
  assert(choice.ready.at(0).command == "Steve");
  assert(a.GetStatus().phase == Phase::kLeader);
  assert(a.GetStatus().delivered == 0);

  const auto read = a.BeginReadBarrier();
  assert((read.started_read == ReadBarrier{"file", 1, 1}));
  assert(read.submitted == 0 && read.ready.empty());
  const auto reject = c.Receive(0, To(read, 2));
  assert(a.Receive(2, To(reject, 0)).ready.empty());
  assert(a.GetStatus().phase == Phase::kFollower);

  const auto learned = a.Receive(1, To(choice, 0));
  assert(learned.ready.at(0).slot == read.started_read->slot);
  assert(learned.ready.at(0).command == "Steve");
  assert(!learned.ready.at(0).barrier);
}

void SameSlotDifferentReads() {
  Notebook first, second, third;
  auto a = Driver::Create(kA, first);
  auto b = Driver::Create(kB, second);
  auto c = Driver::Create(kC, third);
  OpenEmptyBallot(a, 0, b, 1);
  const auto old = a.BeginReadBarrier();

  // Lose both of A's requests. B can mark the same slot in its own ballot.
  OpenEmptyBallot(b, 1, c, 2);
  const auto read = b.BeginReadBarrier();
  assert(old.started_read->slot == read.started_read->slot);
  assert(old.started_read != read.started_read);
  const auto retry = b.Retry();
  assert(!retry.started_read && retry.outgoing.at(0).bytes == read.outgoing.at(0).bytes);
  const auto ack = c.Receive(1, To(retry, 2));
  const auto answer = b.Receive(2, To(ack, 1));
  assert(answer.ready.at(0).barrier == read.started_read);
  const auto learned = a.Receive(1, To(answer, 0));
  assert(learned.ready.at(0).barrier == read.started_read);
  assert(learned.ready.at(0).barrier != old.started_read);
}

void WaitForTheCommand() {
  Notebook first, second, third;
  auto b = Driver::Create(kB, second);
  auto c = Driver::Create(kC, third);
  Step pending;
  {
    auto a = Driver::Create(kA, first);
    OpenEmptyBallot(a, 0, b, 1);
    const auto proposal = a.Submit("");
    (void)b.Receive(0, To(proposal, 1));
    pending = a.BeginReadBarrier();
    (void)b.Receive(0, To(pending, 1));
  }

  // C learns the marker first. The empty command is still missing.
  const auto promise = b.Receive(2, To(c.Prepare(), 1));
  const auto adopted = c.Receive(1, To(promise, 2));
  const auto early = b.Receive(2, To(adopted, 1, 1));
  const auto marker = c.Receive(1, To(early, 2));
  assert(marker.ready.empty() && c.GetStatus().delivered == 0);
  const auto late = b.Receive(2, To(adopted, 1));
  const auto ordered = c.Receive(1, To(late, 2));
  assert(!ordered.started_read && ordered.ready.size() == 2);
  assert(ordered.ready[0].command == "" && !ordered.ready[0].barrier);
  assert(!ordered.ready[1].command && ordered.ready[1].barrier == pending.started_read);
  assert((ordered.ready[1].barrier == ReadBarrier{"file", 2, 1}));

  auto back = Driver::Reopen(kA, first);
  assert(back.Receive(2, To(marker, 0)).ready.empty());
  const auto replay = back.Receive(2, To(ordered, 0));
  assert(replay.ready.at(1).barrier == pending.started_read);
  assert(back.Receive(2, To(marker, 0)).ready.empty());
}

void SameStep() {
  Notebook disk;
  const Options options{"file", 0, {1, 1, 1}};
  {
    auto a = Driver::Create(options, disk);
    (void)a.Prepare();
    const auto first = a.BeginReadBarrier();
    const auto second = a.BeginReadBarrier();
    assert(first.ready.at(0).barrier == first.started_read);
    assert(second.ready.at(0).barrier == second.started_read);
    assert(second.started_read != first.started_read);

    // The fee book can use the same slot and ballot as the file. Its
    // marker must never release a read of the name in file 1042.
    assert((second.started_read == ReadBarrier{"file", 2, 1}));
    assert((second.started_read != ReadBarrier{"fees", 2, 1}));
  }

  auto back = Driver::Reopen(options, disk);
  // Recovery delivers both old markers. Only the next read gets a new ticket.
  const auto recovery = back.Prepare();
  assert(!recovery.started_read && recovery.ready.size() == 2);
  assert((recovery.ready.at(1).barrier == ReadBarrier{"file", 2, 1}));
  const auto fresh = back.BeginReadBarrier();
  assert((fresh.started_read == ReadBarrier{"file", 3, 2}));
  assert(fresh.ready.at(0).barrier == fresh.started_read);
}

}  // namespace
}  // namespace quorumkit::paxos::test

int main() {
  quorumkit::paxos::test::OldLeader();
  quorumkit::paxos::test::SameSlotDifferentReads();
  quorumkit::paxos::test::WaitForTheCommand();
  quorumkit::paxos::test::SameStep();
}
