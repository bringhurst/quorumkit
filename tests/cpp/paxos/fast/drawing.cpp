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
// power. Which caption can win? Try the two proposals from
// HistoryTests.FastDrawing. Give E the last vote, then cut its power.
using Notebook = test::DrawingStore;
using test::Reject;
using test::To;

constexpr Peer A = 0, B = 1, C = 2, D = 3, E = 4;

Group Cover(Peer peer) { return {"book", peer, {5, 3, 3, 4}}; }

void Check(const Step& step, std::string_view name) {
  assert(step.ready.size() == 1 && step.ready[0].slot == 1);
  assert(step.ready[0].command == name && !step.ready[0].barrier);
}

struct Desks {
  std::array<Notebook, 5> disks;
  std::array<std::optional<Drawing>, 5> peers;

  Desks() {
    for (Peer i = 0; i < peers.size(); ++i) {
      peers[i].emplace(Drawing::Create(Cover(i), disks[i]));
    }
  }

  Drawing& operator[](Peer i) { return peers.at(i).value(); }

  void Restart(Peer i) {
    peers[i].reset();
    peers[i].emplace(Drawing::Reopen(Cover(i), disks[i]));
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

void HiddenDecision() {
  Desks desks;
  assert(desks[A].Propose(1, "Steve").outgoing.empty());
  const auto invitation = desks.Open();
  assert(desks[E].GetStatus().promised == 0);
  assert(desks[E].Propose(11, "Steve").outgoing.empty());
  assert(To(desks[A].Retry(), E) == To(invitation, E));

  const auto a = desks[A].Propose(1, "Steve");
  const auto b = desks[B].Propose(1, "Shirley");
  const auto c = desks[C].Propose(1, "Steve");
  const auto d = desks[D].Propose(1, "Steve");
  const auto e = desks[E].Propose(1, "Steve");
  assert(desks[B].Propose(1, "Steve").outgoing.empty());
  assert(desks[B].GetStatus().accepted == 1);

  // B needs four matching saves even after hearing from all but E.
  assert(desks.Send(A, a, B).ready.empty());
  assert(desks.Send(C, c, B).ready.empty());
  assert(desks.Send(D, d, B).ready.empty());
  assert(desks.Send(D, d, B).ready.empty());
  Check(desks.Send(E, e, B), "Steve");
  assert(desks.Send(E, e, B).ready.empty());

  // Lose every other notice and B's learner. Repeat the old invitation
  // after B reopens. Its disk still says Shirley.
  for (Peer peer : {A, B, C, D, E}) {
    desks.Restart(peer);
    assert(!desks[peer].GetStatus().delivered && desks[peer].GetStatus().open == 0);
  }
  desks.disks[B].publish = [](std::string) { throw std::logic_error("Repeated vote wrote twice"); };
  assert(desks[B].Propose(1, "Shirley").outgoing.empty());
  assert(To(desks.Send(A, invitation, B), A) == To(b, A));
  assert(desks[B].Propose(1, "Steve").outgoing.empty());
  assert(To(desks[B].Propose(1, "Shirley"), A) == To(b, A));
  desks.disks[B].publish = {};

  const auto fixed = desks.Collect(desks[A].Recover("Shirley"));
  assert(fixed.outgoing.size() == 8 && desks[A].GetStatus().accepted == 2);
  assert(desks.Send(A, invitation, B).outgoing.size() == 1);
  assert(desks[B].Propose(1, "Shirley").outgoing.empty());
  const auto secondB = desks.Send(A, fixed, B);
  const auto secondC = desks.Send(A, fixed, C);
  assert(desks.Send(B, secondB, A).ready.empty());
  assert(desks.Send(B, b, A).ready.empty());
  Check(desks.Send(C, secondC, A), "Steve");

  // D missed all the votes until the coordinator repeated its send.
  const auto retry = desks[A].Retry();
  assert(To(retry, D) == To(fixed, D));
  assert(desks.Send(A, retry, D, 1).ready.empty());
  assert(desks.Send(C, secondC, D).ready.empty());
  Check(desks.Send(A, retry, D), "Steve");
  assert(desks[D].GetStatus().delivered);
}

void Collision() {
  Desks desks;
  desks.Open();
  (void)desks[A].Propose(1, "Steve");
  (void)desks[B].Propose(1, "Shirley");
  (void)desks[D].Propose(1, "Steve");
  (void)desks[E].Propose(1, "Shirley");

  // C never voted. With ABC frozen, neither command could have won.
  // A real empty command makes a useful third proposal.
  const auto fixed = desks.Collect(desks[A].Recover(""));
  const auto b = desks.Send(A, fixed, B);
  const auto c = desks.Send(A, fixed, C);
  assert(desks.Send(B, b, A).ready.empty());
  Check(desks.Send(C, c, A), "");

  // A later fast prepare must issue that command without reopening
  // the drawing. It still needs four matching votes in a fast round.
  const auto next = desks.Collect(desks[A].OpenFast());
  assert(desks[A].GetStatus().open == 0 && desks[A].GetStatus().accepted == 11);
  assert(desks[A].Propose(11, "Steve").outgoing.empty());
  const auto b11 = desks.Send(A, next, B);
  const auto c11 = desks.Send(A, next, C);
  assert(desks.Send(B, b11, E).ready.empty());
  assert(desks.Send(C, c11, E).ready.empty());
  assert(desks.Send(A, next, E, 1).ready.empty());
  Check(desks.Send(A, next, E), "");
}

void LostPromises() {
  Desks desks;
  const auto prepare = desks[A].OpenFast();
  const auto late = desks.Send(A, prepare, C);
  const auto retry = desks[A].Retry();
  assert(desks[A].GetStatus().preparing == 11);
  assert(desks.Send(C, late, A).outgoing.empty());
  const auto invitation = desks.Collect(retry);
  assert(desks[A].GetStatus().open == 11);

  const auto takeover = desks[B].Recover("Glen");
  assert(desks[B].GetStatus().preparing == 14);
  const auto promise = desks.Send(B, takeover, A);
  assert(desks[A].GetStatus().open == 0 && desks[A].Retry().outgoing.empty());
  const auto refusal = desks.Send(A, invitation, B);
  assert(desks.Send(B, refusal, A).outgoing.empty());
  assert(desks.Send(A, promise, B).outgoing.empty());
  const auto again = desks[B].Retry();
  assert(desks[B].GetStatus().preparing == 24 && again.outgoing.size() == 4);

  desks.Restart(A);
  assert(desks[A].GetStatus().promised == 14);
  const auto low = desks[A].OpenFast();
  assert(desks[A].GetStatus().preparing == 21);
  assert(desks.Send(B, desks.Send(A, low, B), A).outgoing.empty());
  assert(desks[A].GetStatus().preparing == 0);
  (void)desks[A].Recover("Gale");
  assert(desks[A].GetStatus().preparing == 32);
}

void LastVote(bool published) {
  Desks desks;
  desks.Open();
  for (Peer peer : {A, C, D}) {
    (void)desks[peer].Propose(1, "Steve");
  }
  (void)desks[B].Propose(1, "Shirley");

  auto& disk = desks.disks[E];
  disk.publish = [&](std::string image) {
    Reject<Stopped>([&] { (void)desks[E].GetStatus(); });
    if (published) {
      disk.image = std::move(image);
    }
    throw std::runtime_error("Power loss");
  };
  Reject<std::runtime_error>([&] { (void)desks[E].Propose(1, "Steve"); });
  Reject<Stopped>([&] { (void)desks[E].Retry(); });
  disk.publish = {};
  desks.Restart(E);
  assert(desks[E].GetStatus().accepted == (published ? 1 : 0));

  // B, E and A answer. E's interrupted save decides whether Steve
  // could have won. All of C and D's reports are still missing.
  const auto ask = desks[B].Recover("Shirley");
  assert(desks.Send(E, desks.Send(B, ask, E), B).outgoing.empty());
  const auto fixed = desks.Send(A, desks.Send(B, ask, A), B);
  const auto a = desks.Send(B, fixed, A);
  const auto e = desks.Send(B, fixed, E);
  assert(desks.Send(A, a, B).ready.empty());
  Check(desks.Send(E, e, B), published ? "Steve" : "Shirley");
}

// A single Recover call on one voter saves a promise and a vote. Cut
// power around each save. Only a published vote can constrain round four.
void OwnerPower(int cut, bool published) {
  Notebook disk;
  const Group group{"book", A, {1, 1, 1, 1}};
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
  const Group group{"book", A, {1, 1, 1, 1}};
  const std::string command("S\0", 2);
  {
    auto a = Drawing::Create(group, disk);
    assert(a.OpenFast().outgoing.empty());
    Check(a.Propose(1, command), command);
    assert(a.Retry().ready.empty());
  }
  auto a = Drawing::Reopen(group, disk);
  Check(a.Recover("Glen"), command);
}

}  // namespace
}  // namespace quorumkit::paxos::fast

int main() {
  namespace fast = quorumkit::paxos::fast;
  fast::HiddenDecision();
  fast::Collision();
  fast::LostPromises();
  for (bool published : {false, true}) {
    fast::LastVote(published);
    fast::OwnerPower(1, published);
    fast::OwnerPower(2, published);
  }
  fast::SingleVoter();
}
