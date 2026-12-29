#include <cassert>
#include <iostream>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../../cpp/paxos/notebook.hpp"
#include "oracle.hpp"

namespace quorumkit::paxos::test {
namespace {

// Alice's request is the only vote on page three. C loses the second
// page. B closes all the slots in the meantime. Can C still recover
// Alice's request? Use A's late promise to try to dislodge B from the quorum.
constexpr Slot kAlice = 514;

template <class Group>
struct Door {
  Group options;
  Oracle& oracle;
  Notebook disk;
  Driver driver;
  Slot applied = 0;
  std::set<Slot> pages;

  Door(const Group& group, Peer peer, Oracle& observer) : options(group), oracle(observer), driver(Open(peer)) {}

  Driver Open(Peer peer) {
    options.peer = peer;
    disk.publish = [this](Journal::Update update) {
      disk.Commit(std::move(update));
      oracle.Saved(options, *disk.image);
    };
    return Driver::Create(options, disk);
  }

  Step From(Peer sender, const Step& step) { return Receive(sender, To(step, options.peer)); }

  Step Receive(Peer sender, std::string_view bytes) {
    const auto row = oracle.Received(options, sender, bytes);
    if (sender == 1 && row && row->last != 0) {
      pages.insert(row->after);
    }

    return Send(driver.Receive(sender, bytes));
  }

  Step Send(Step step) const {
    for (const auto& packet : step.outgoing) {
      oracle.Sent(options, packet);
    }

    return step;
  }

  void Apply(const Step& step) {
    if (step.restored) {
      assert(step.restored->cut == 1 && step.restored->state == "Steve");
      applied = 1;
    }
    for (const auto& decision : step.ready) {
      oracle.Delivered("fees", decision, applied);
      ++applied;
    }
    assert(applied == driver.GetStatus().delivered);
  }
};

void Drawing(const auto& group) {
  Oracle oracle;
  Door a(group, 0, oracle), b(group, 1, oracle), c(group, 2, oracle);
  const auto prepare = a.Send(a.driver.Prepare());
  (void)a.From(1, b.From(0, prepare));
  for (Slot slot = 1; slot <= kAlice; ++slot) {
    const std::string name = slot == kAlice ? "Alice" : "Steve";
    oracle.Offered(name);
    const auto proposal = a.Send(a.driver.Submit(name));
    const auto decision = a.From(1, b.From(0, proposal));
    a.Apply(decision);
    b.Apply(b.From(0, decision));
  }

  b.driver.SaveCheckpoint({1, "Steve"});
  const auto takeover = c.Send(c.driver.Prepare());
  const auto first = b.From(2, takeover);
  const auto second = c.From(1, first);
  const auto lost = b.From(2, second);
  assert(c.From(1, first).outgoing.empty());
  assert(c.From(0, a.From(2, takeover)).outgoing.empty());
  assert(c.driver.GetStatus().phase == Phase::kPreparing);
  Reject<std::logic_error>([&] { (void)c.driver.Submit("Bob"); });

  // No live votes remain on B's disk. A retry must find the frozen row.
  b.driver.SaveCheckpoint({kAlice, "Alice"});
  assert(Reference::Recover(b.options, *b.disk.image).accepted.empty());
  const auto retry = c.Send(c.driver.Retry());
  assert(To(retry, 1) == To(second, 1));
  const auto page = b.From(2, retry);
  assert(To(page, 2) == To(lost, 2));
  const auto third = c.From(1, page);
  assert(c.From(1, lost).outgoing.empty());
  assert(To(c.Send(c.driver.Retry()), 1) == To(third, 1));

  // Keep a second observer just before the last page. Show it the same
  // two writes at C. It should accept the checkpoint and reject the vote.
  auto missing = oracle;
  std::vector<Journal::Contents> writes;
  const auto save = c.disk.publish;
  c.disk.publish = [&](Journal::Update update) {
    save(std::move(update));
    writes.push_back(*c.disk.image);
  };

  const auto end = b.From(2, third);
  const auto request = c.From(1, end);
  const auto copy = b.From(2, request);
  auto votes = c.From(1, copy);
  c.disk.publish = save;
  c.Apply(votes);
  assert(c.applied == 1 && c.driver.GetStatus().phase == Phase::kLeader);

  assert(writes.size() == 2);
  missing.Saved(c.options, writes.front());
  try {
    missing.Saved(c.options, writes.back());
    assert(false);
  } catch (const std::runtime_error& error) {
    assert(std::string_view(error.what()) == "Proposal before the last page of votes");
  }

  // B has closed these slots. C can get a second vote from A.
  for (;;) {
    for (const auto& packet : votes.outgoing) {
      if (packet.to == 0) {
        const auto reply = a.Receive(2, packet.bytes);
        c.Apply(c.From(0, reply));
      }
    }
    if (!votes.more) {
      break;
    }

    votes = c.Send(c.driver.Retry());
  }
  assert(c.applied == kAlice && oracle.Choice(kAlice).command == "Alice");
  oracle.Offered("Bob");
  const auto next = c.Send(c.driver.Submit("Bob"));
  assert(next.submitted == kAlice + 1);
  assert(c.pages == std::set<Slot>({0, 257, 513}));
  const auto cut = c.driver.GetStatus().cut;
  std::cout << "cut=" << cut << " votes=" << c.applied - cut << " pages=" << c.pages.size()
            << " next=" << next.submitted << '\n';
}

}  // namespace
}  // namespace quorumkit::paxos::test

int main() {
  using quorumkit::paxos::test::Drawing;

  Drawing(quorumkit::paxos::Options{"fees", 0, {3, 2, 2}, "name/1"});

  // Both AB and BC need B to prepare. B alone can choose the first
  // request. A and C can choose the same command again after B closes it.
  Drawing(quorumkit::paxos::FamilyOptions{"fees", 0, 3, {3, 6}, {2, 5}, "name/1"});
}
