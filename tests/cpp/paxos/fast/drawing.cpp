#include "quorumkit/paxos/fast/drawing.hpp"

#include <array>
#include <cassert>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#include "../notebook.hpp"

namespace quorumkit::paxos::fast {
namespace {

// A opens a fast round and goes home. B saves Shirley and loses
// power. Who can still sell the drawing? Try the same two orders as
// HistoryTests.FastDrawing. Give E the last vote, then cut its power.
using Notebook = test::DrawingStore;
using test::Reject;
using test::To;

constexpr Peer A = 0, B = 1, C = 2, D = 3, E = 4;

Group Moon(Peer peer) { return {"moon", peer, {5, 3, 3, 4}}; }

void Check(const Step& step, std::string_view name) {
  assert(step.ready.size() == 1 && step.ready[0].slot == 1);
  assert(step.ready[0].command == name && !step.ready[0].barrier);
}

struct Shop {
  std::array<Notebook, 5> disks;
  std::array<std::optional<Drawing>, 5> peers;

  Shop() {
    for (Peer i = 0; i < peers.size(); ++i) {
      peers[i].emplace(Drawing::Create(Moon(i), disks[i]));
    }
  }

  Drawing& operator[](Peer i) { return peers.at(i).value(); }

  void Restart(Peer i) {
    peers[i].reset();
    peers[i].emplace(Drawing::Reopen(Moon(i), disks[i]));
  }

  Step Send(Peer from, const Step& step, Peer to, size_t skip = 0) {
    return peers[to]->Receive(from, To(step, to, skip));
  }

  Step Collect(const Step& prepare) {
    const auto first = Send(A, prepare, B);
    const auto second = Send(A, prepare, C);
    const auto late = Send(A, prepare, D);
    assert(Send(B, first, A).outgoing.empty());
    assert(Send(B, first, A).outgoing.empty());
    assert(peers[A]->GetStatus().preparing != 0);

    const auto invitation = Send(C, second, A);
    assert(Send(D, late, A).outgoing.empty());
    assert(peers[A]->GetStatus().preparing == 0);
    return invitation;
  }

  Step Open() {
    const auto invitation = Collect(peers[A]->OpenFast());
    assert(invitation.outgoing.size() == 4);
    for (Peer to : {B, C, D, E}) {
      assert(Send(A, invitation, to).outgoing.empty());
      assert(peers[to]->GetStatus().open == 1);
    }
    return invitation;
  }
};

void HiddenSale() {
  Shop shop;
  assert(shop[A].Propose(1, "Steve").outgoing.empty());
  const auto invitation = shop.Open();
  assert(shop[E].GetStatus().promised == 0);
  assert(shop[E].Propose(11, "Steve").outgoing.empty());
  assert(To(shop[A].Retry(), E) == To(invitation, E));

  const auto a = shop[A].Propose(1, "Steve");
  const auto b = shop[B].Propose(1, "Shirley");
  const auto c = shop[C].Propose(1, "Steve");
  const auto d = shop[D].Propose(1, "Steve");
  const auto e = shop[E].Propose(1, "Steve");
  assert(shop[B].Propose(1, "Steve").outgoing.empty());
  assert(shop[B].GetStatus().accepted == 1);

  // B needs four matching saves even after hearing from all but E.
  assert(shop.Send(A, a, B).ready.empty());
  assert(shop.Send(C, c, B).ready.empty());
  assert(shop.Send(D, d, B).ready.empty());
  assert(shop.Send(D, d, B).ready.empty());
  Check(shop.Send(E, e, B), "Steve");
  assert(shop.Send(E, e, B).ready.empty());

  // Lose every other notice and B's learner. Repeat the old invitation
  // after B reopens. Its disk still says Shirley.
  for (Peer peer : {A, B, C, D, E}) {
    shop.Restart(peer);
    assert(!shop[peer].GetStatus().delivered && shop[peer].GetStatus().open == 0);
  }
  shop.disks[B].publish = [](std::string) { throw std::logic_error("Repeated vote wrote twice"); };
  assert(shop[B].Propose(1, "Shirley").outgoing.empty());
  assert(To(shop.Send(A, invitation, B), A) == To(b, A));
  assert(shop[B].Propose(1, "Steve").outgoing.empty());
  assert(To(shop[B].Propose(1, "Shirley"), A) == To(b, A));
  shop.disks[B].publish = {};

  const auto fixed = shop.Collect(shop[A].Recover("Shirley"));
  assert(fixed.outgoing.size() == 8 && shop[A].GetStatus().accepted == 2);
  assert(shop.Send(A, invitation, B).outgoing.size() == 1);
  assert(shop[B].Propose(1, "Shirley").outgoing.empty());
  const auto secondB = shop.Send(A, fixed, B);
  const auto secondC = shop.Send(A, fixed, C);
  assert(shop.Send(B, secondB, A).ready.empty());
  assert(shop.Send(B, b, A).ready.empty());
  Check(shop.Send(C, secondC, A), "Steve");

  // D missed all the votes until the coordinator repeated its send.
  const auto retry = shop[A].Retry();
  assert(To(retry, D) == To(fixed, D));
  assert(shop.Send(A, retry, D, 1).ready.empty());
  assert(shop.Send(C, secondC, D).ready.empty());
  Check(shop.Send(A, retry, D), "Steve");
  assert(shop[D].GetStatus().delivered);
}

void Collision() {
  Shop shop;
  shop.Open();
  (void)shop[A].Propose(1, "Steve");
  (void)shop[B].Propose(1, "Shirley");
  (void)shop[D].Propose(1, "Steve");
  (void)shop[E].Propose(1, "Shirley");

  // C never voted. With ABC frozen, neither command could have won.
  // A real empty command makes a useful third order.
  const auto fixed = shop.Collect(shop[A].Recover(""));
  const auto b = shop.Send(A, fixed, B);
  const auto c = shop.Send(A, fixed, C);
  assert(shop.Send(B, b, A).ready.empty());
  Check(shop.Send(C, c, A), "");

  // A later fast prepare must issue that command without reopening
  // the drawing. It still needs four matching votes in a fast round.
  const auto next = shop.Collect(shop[A].OpenFast());
  assert(shop[A].GetStatus().open == 0 && shop[A].GetStatus().accepted == 11);
  assert(shop[A].Propose(11, "Steve").outgoing.empty());
  const auto b11 = shop.Send(A, next, B);
  const auto c11 = shop.Send(A, next, C);
  assert(shop.Send(B, b11, E).ready.empty());
  assert(shop.Send(C, c11, E).ready.empty());
  assert(shop.Send(A, next, E, 1).ready.empty());
  Check(shop.Send(A, next, E), "");
}

void LostPromises() {
  Shop shop;
  const auto prepare = shop[A].OpenFast();
  const auto late = shop.Send(A, prepare, C);
  const auto retry = shop[A].Retry();
  assert(shop[A].GetStatus().preparing == 11);
  assert(shop.Send(C, late, A).outgoing.empty());
  const auto invitation = shop.Collect(retry);
  assert(shop[A].GetStatus().open == 11);

  const auto takeover = shop[B].Recover("Bo");
  assert(shop[B].GetStatus().preparing == 14);
  const auto promise = shop.Send(B, takeover, A);
  assert(shop[A].GetStatus().open == 0 && shop[A].Retry().outgoing.empty());
  const auto refusal = shop.Send(A, invitation, B);
  assert(shop.Send(B, refusal, A).outgoing.empty());
  assert(shop.Send(A, promise, B).outgoing.empty());
  const auto again = shop[B].Retry();
  assert(shop[B].GetStatus().preparing == 24 && again.outgoing.size() == 4);

  shop.Restart(A);
  assert(shop[A].GetStatus().promised == 14);
  const auto low = shop[A].OpenFast();
  assert(shop[A].GetStatus().preparing == 21);
  assert(shop.Send(B, shop.Send(A, low, B), A).outgoing.empty());
  assert(shop[A].GetStatus().preparing == 0);
  (void)shop[A].Recover("Ada");
  assert(shop[A].GetStatus().preparing == 32);
}

void LastVote(bool published) {
  Shop shop;
  shop.Open();
  for (Peer peer : {A, C, D}) {
    (void)shop[peer].Propose(1, "Steve");
  }
  (void)shop[B].Propose(1, "Shirley");

  auto& disk = shop.disks[E];
  disk.publish = [&](std::string image) {
    Reject<Stopped>([&] { (void)shop[E].GetStatus(); });
    if (published) {
      disk.image = std::move(image);
    }
    throw std::runtime_error("Power loss");
  };
  Reject<std::runtime_error>([&] { (void)shop[E].Propose(1, "Steve"); });
  Reject<Stopped>([&] { (void)shop[E].Retry(); });
  disk.publish = {};
  shop.Restart(E);
  assert(shop[E].GetStatus().accepted == (published ? 1 : 0));

  // B, E and A answer. E's interrupted save decides whether Steve
  // could have won. All of C and D's reports are still missing.
  const auto ask = shop[B].Recover("Shirley");
  assert(shop.Send(E, shop.Send(B, ask, E), B).outgoing.empty());
  const auto fixed = shop.Send(A, shop.Send(B, ask, A), B);
  const auto a = shop.Send(B, fixed, A);
  const auto e = shop.Send(B, fixed, E);
  assert(shop.Send(A, a, B).ready.empty());
  Check(shop.Send(E, e, B), published ? "Steve" : "Shirley");
}

// A single Recover call on one voter saves a promise and a vote. Cut
// power around each save. Only a published vote can constrain round four.
void OwnerPower(int cut, bool published) {
  Notebook disk;
  const Group group{"moon", A, {1, 1, 1, 1}};
  {
    auto owner = Drawing::Create(group, disk);
    int saves = 0;
    disk.publish = [&](std::string image) {
      ++saves;
      if (saves != cut || published) {
        disk.image = std::move(image);
      }
      if (saves == cut) {
        throw std::runtime_error("Power loss");
      }
    };
    Reject<std::runtime_error>([&] { (void)owner.Recover("Steve"); });
    assert(saves == cut);
    Reject<Stopped>([&] { (void)owner.OpenFast(); });
    disk.publish = {};
  }

  auto owner = Drawing::Reopen(group, disk);
  const bool chosen = cut == 2 && published;
  const bool promised = cut == 2 || published;
  assert(owner.GetStatus().promised == (promised ? 2 : 0));
  assert(owner.GetStatus().accepted == (chosen ? 2 : 0));
  Check(owner.Recover("Shirley"), chosen ? "Steve" : "Shirley");
  assert(owner.GetStatus().accepted == (promised ? 4 : 2));
}

void SingleVoter() {
  Notebook disk;
  const Group group{"moon", A, {1, 1, 1, 1}};
  const std::string order("S\0", 2);
  {
    auto a = Drawing::Create(group, disk);
    assert(a.OpenFast().outgoing.empty());
    Check(a.Propose(1, order), order);
    assert(a.Retry().ready.empty());
  }
  auto a = Drawing::Reopen(group, disk);
  Check(a.Recover("Bo"), order);
}

}  // namespace
}  // namespace quorumkit::paxos::fast

int main() {
  namespace fast = quorumkit::paxos::fast;
  fast::HiddenSale();
  fast::Collision();
  fast::LostPromises();
  for (bool published : {false, true}) {
    fast::LastVote(published);
    fast::OwnerPower(1, published);
    fast::OwnerPower(2, published);
  }
  fast::SingleVoter();
}
