#include <array>
#include <bit>
#include <cassert>
#include <iostream>
#include <string>
#include <vector>

#include "notebook.hpp"
#include "quorumkit/paxos/driver.hpp"

namespace quorumkit::paxos::test {
namespace {

// BE chose Ada. D gets promises from DEF. Which name can CF choose
// next? Reopen E with and without a checkpoint. See Flexible Paxos,
// section 4.3 and HistoryTests.Columns.
constexpr Peer kA = 0, kB = 1, kC = 2, kD = 3, kE = 4, kF = 5;

FamilyOptions Grid(Peer peer, bool compact = false) {
  FamilyOptions options{"moon", peer, 6, {7, 56}, {9, 18, 36}};
  if (compact) {
    options.checkpoint_format = "till/1";
  }
  return options;
}

struct Shop {
  std::array<Notebook, 6> disks;
  std::vector<Driver> tills;

  explicit Shop(bool compact = false) {
    for (Peer p = 0; p < disks.size(); ++p) {
      tills.push_back(Driver::Create(Grid(p, compact), disks[p]));
    }
  }

  // Return one voter's reply to the owner of a ballot.
  Step RoundTrip(Peer owner, const Step& step, Peer voter) {
    const auto answer = tills[voter].Receive(owner, To(step, voter));
    return tills[owner].Receive(voter, To(answer, owner));
  }
};

// Interrupt each phase separately. Keep a live proposer whenever the
// shop has power anywhere. Deliver each surviving reply twice.
void Outages() {
  unsigned prepared = 0, chosen = 0, both = 0;
  for (unsigned up = 1; up < 64; ++up) {
    Shop shop;
    const Peer owner = std::countr_zero(up);
    auto& leader = shop.tills[owner];
    const auto prepare = leader.Prepare();
    for (Peer peer = 0; peer < 6; ++peer) {
      if (peer != owner && (up & (1u << peer))) {
        const auto reply = shop.tills[peer].Receive(owner, To(prepare, peer));
        (void)leader.Receive(peer, To(reply, owner));
        (void)leader.Receive(peer, To(reply, owner));
      }
    }

    const unsigned upstairs = up & 7;
    const unsigned downstairs = up >> 3;
    const bool row = leader.GetStatus().phase == Phase::kLeader;
    assert(row == (upstairs == 7 || downstairs == 7));

    // Restore power just long enough to prepare, then repeat the outage.
    if (!row) {
      for (Peer peer = 0; peer < 6; ++peer) {
        if (!(up & (1u << peer))) {
          (void)shop.RoundTrip(owner, prepare, peer);
        }
      }
    }
    const auto accept = leader.Submit("Ada");
    for (Peer peer = 0; peer < 6; ++peer) {
      if (peer != owner && (up & (1u << peer))) {
        const auto vote = shop.tills[peer].Receive(owner, To(accept, peer));
        (void)leader.Receive(peer, To(vote, owner));
        assert(leader.Receive(peer, To(vote, owner)).ready.empty());
      }
    }

    const bool column = leader.GetStatus().delivered == 1;
    assert(column == ((upstairs & downstairs) != 0));
    prepared += row;
    chosen += column;
    both += row && column;
  }

  // With all six tills off, neither phase can start.
  assert(prepared == 15 && chosen == 37 && both == 13);
  std::cout << "Live owner: prepare=" << prepared << " accept=" << chosen << " both=" << both << '\n';
}

void Takeover(bool compact) {
  Shop shop(compact);
  auto& tills = shop.tills;
  const auto prepare = tills[kA].Prepare();
  (void)shop.RoundTrip(kA, prepare, kB);
  (void)shop.RoundTrip(kA, prepare, kC);
  const auto order = tills[kA].Submit("Ada");
  assert(shop.RoundTrip(kA, order, kB).ready.empty());
  const auto sold = shop.RoundTrip(kA, order, kE);
  assert(sold.ready.at(0).command == "Ada");

  const std::string receipt = "Ada/1" + std::string(65536, 'x');
  if (compact) {
    for (Peer p : {kA, kB, kE}) {
      if (p != kA) {
        assert(tills[p].Receive(kA, To(sold, p)).ready.at(0).command == "Ada");
      }
      tills[p].SaveCheckpoint({1, receipt});
    }
  }

  // A and B stay silent. E is the only responder with news of the sale.
  tills.clear();
  for (Peer p = 0; p < 6; ++p) {
    tills.push_back(Driver::Reopen(Grid(p, compact), shop.disks[p]));
  }

  const auto next = tills[kD].Prepare();
  (void)shop.RoundTrip(kD, next, kC);
  (void)shop.RoundTrip(kD, next, kF);
  assert(tills[kD].GetStatus().phase == Phase::kPreparing);

  const auto recovery = shop.RoundTrip(kD, next, kE);
  if (compact) {
    Reject<std::logic_error>([&] { (void)tills[kD].Submit("Bo"); });
    const auto request = shop.RoundTrip(kD, recovery, kE);
    assert(To(tills[kD].Retry(), kE) == To(request, kE));
    const auto done = shop.RoundTrip(kD, request, kE);
    assert(done.restored.value().state == receipt && done.ready.empty());
  } else {
    assert(shop.RoundTrip(kD, recovery, kC).ready.empty());
    const auto result = shop.RoundTrip(kD, recovery, kF);
    assert(result.ready.at(0).command == "Ada");
  }

  const auto second = tills[kD].Submit("Bo");
  assert(second.submitted == 2);
  assert(shop.RoundTrip(kD, second, kC).ready.empty());
  assert(shop.RoundTrip(kD, second, kF).ready.at(0).command == "Bo");
  std::cout << (compact ? "Checkpoint" : "Full log") << ": Ada in 1, Bo in 2\n";
}

void Policy(bool compact) {
  Notebook source, target;
  auto receiver = Driver::Create(Grid(kB, compact), target);
  auto changed = Grid(kA, compact);
  changed.accepts = {10, 17, 36};  // BD, AE and CF. Same number and sizes of sets.
  const Options counts{"moon", kA, {6, 4, 3}, changed.checkpoint_format};
  {
    auto sender = Driver::Create(changed, source);
    assert(receiver.Receive(kA, To(sender.Prepare(), kB)).outgoing.empty());
    assert(receiver.GetStatus().promised == 0);
  }
  Reject<std::runtime_error>([&] { (void)Driver::Reopen(Grid(kA, compact), source); });
  Reject<std::runtime_error>([&] { (void)Driver::Reopen(counts, source); });
  assert(Driver::Reopen(changed, source).GetStatus().promised == 1);

  Notebook old;
  {
    auto sender = Driver::Create(counts, old);
    assert(receiver.Receive(kA, To(sender.Prepare(), kB)).outgoing.empty());
  }
  Reject<std::runtime_error>([&] { (void)Driver::Reopen(changed, old); });
  assert(receiver.GetStatus().promised == 0);

  Notebook empty;
  changed.prepares = {7};
  changed.accepts = {24};  // DE misses ABC.
  Reject<std::invalid_argument>([&] { (void)Driver::Create(changed, empty); });
  assert(!empty.image);
}

}  // namespace
}  // namespace quorumkit::paxos::test

int main() {
  quorumkit::paxos::test::Outages();
  for (bool compact : {false, true}) {
    quorumkit::paxos::test::Takeover(compact);
    quorumkit::paxos::test::Policy(compact);
  }
}
