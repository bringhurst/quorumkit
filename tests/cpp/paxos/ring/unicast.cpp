#include "quorumkit/paxos/ring/unicast.hpp"

#include <array>
#include <cassert>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#include "../notebook.hpp"

namespace quorumkit::paxos::ring {
namespace {

// B disappears. Can A reach C over a different link? Try a shortcut,
// then try a new ballot. Only the new ballot can change the path.
using Notebook = test::DrawingStore;
using test::Reject;

constexpr Peer A = 0, B = 1, C = 2, D = 3, E = 4;
const Path kFirst{A, B, C, D, E};
const Path kSecond{A, D, E, C};

const std::string& To(const Step& step, Peer destination) {
  for (const auto& packet : step.outgoing) {
    if (packet.to == destination) {
      return packet.bytes;
    }
  }
  throw std::logic_error("Missing ring packet");
}

struct Desks {
  std::array<Notebook, 5> disks;
  std::array<std::optional<Unicast>, 5> peers;

  Desks() {
    for (Peer i = 0; i < peers.size(); ++i) {
      peers[i].emplace(Unicast::Create({"book", i, 5}, disks[i]));
    }
  }

  Unicast& operator[](Peer i) { return peers.at(i).value(); }

  void Restart(Peer i) {
    peers[i].reset();
    peers[i].emplace(Unicast::Reopen({"book", i, 5}, disks[i]));
  }

  Step Send(Peer from, const Step& step, Peer to) { return peers[to]->Receive(from, To(step, to)); }

  Step Start(const Path& path, const std::string& name) {
    const auto owner = path[0];
    const auto prepare = peers[owner]->Propose(path, name);
    assert(prepare.outgoing.size() == 2);
    const auto left = Send(owner, prepare, path[1]);
    const auto right = Send(owner, prepare, path[2]);
    assert(Send(path[2], right, owner).outgoing.empty());
    assert(Send(path[2], right, owner).outgoing.empty());
    assert(peers[owner]->GetStatus().promises == 2);
    return Send(path[1], left, owner);
  }
};

void Check(const Step& step, const std::string& name) {
  assert(step.ready.size() == 1 && step.ready.front().slot == 1);
  assert(step.ready.front().command == name && !step.ready.front().barrier);
}

void Shortcut() {
  Desks desks;
  const auto first = desks.Start(kFirst, "Steve");
  assert(first.passed == Path{A} && first.route.path == kFirst);
  assert(desks[C].Receive(A, To(first, B)).outgoing.empty());
  assert(desks[B].Receive(D, To(first, B)).outgoing.empty());
  assert(desks[B].Receive(UINT64_MAX, To(first, B)).outgoing.empty());
  assert(desks[C].GetStatus().accepted == 0);

  const auto second = desks.Send(A, first, B);
  assert((second.passed == Path{A, B}));
  assert(desks[C].Receive(A, To(second, C)).outgoing.empty());
  desks.Restart(B);
  assert(desks[B].GetStatus().pinned == first.route);
  desks.disks[B].publish = [](std::string) { throw std::logic_error("B saved twice"); };
  desks.Restart(A);
  const auto retry = desks[A].Retry();
  assert(To(retry, B) == To(first, B));
  assert(To(desks.Send(A, retry, B), C) == To(second, C));

  const auto won = desks.Send(B, second, C);
  Check(won, "Steve");
  assert((won.passed == Path{A, B, C}));
  const auto duplicate = desks.Send(B, second, C);
  assert(duplicate.ready.empty() && To(duplicate, D) == To(won, D));
  assert(desks[E].Receive(C, To(won, D)).ready.empty());

  // D takes its time. C can still repeat the decision after a restart.
  desks.Restart(C);
  const auto again = desks.Send(B, second, C);
  Check(again, "Steve");
  assert(To(again, D) == To(won, D));
  auto notice = won;
  Peer from = C;
  for (Peer to : {D, E, A, B}) {
    notice = desks.Send(from, notice, to);
    Check(notice, "Steve");
    assert(notice.passed == won.passed && notice.route == won.route);
    from = to;
  }
  assert(notice.outgoing.empty());
  assert(desks[D].GetStatus().accepted == 0 && desks[E].GetStatus().accepted == 0);
}

void Takeover() {
  Desks desks;
  const auto first = desks.Start(kFirst, "Steve");
  const auto second = desks.Send(A, first, B);
  desks.peers[B].reset();
  const auto late = desks.Send(B, second, C);
  Check(late, "Steve");

  const auto next = desks.Start(kSecond, "Shirley");
  assert(next.route.ballot == 6 && next.route.path == kSecond);
  assert(desks[D].Receive(A, To(first, B)).outgoing.empty());
  const auto vote = desks.Send(A, next, D);
  const auto won = desks.Send(D, vote, E);
  Check(won, "Steve");
  assert((won.passed == Path{A, D, E}));

  // The two announcements use different paths. Each visits A once.
  const auto old = desks.Send(C, late, D);
  Check(old, "Steve");
  const auto relay = desks.Send(D, old, E);
  assert(relay.ready.empty() && relay.route.ballot == 1);
  Check(desks.Send(E, relay, A), "Steve");
  const auto current = desks.Send(E, won, C);
  assert(current.ready.empty());
  assert(desks.Send(C, current, A).ready.empty());
  assert(desks[A].GetStatus().pinned == next.route);
}

// D asks D, E and C. Steve can lose if only A and B voted. The third
// save forces D to pick Steve even if nobody saw the announcement.
void ThirdVote(bool saved) {
  Desks desks;
  const auto first = desks.Start(kFirst, "Steve");
  const auto second = desks.Send(A, first, B);
  if (saved) {
    (void)desks.Send(B, second, C);
  }
  desks.Restart(C);

  const auto start = desks.Start({D, E, C}, "Shirley");
  assert(desks.Send(B, second, C).outgoing.empty());
  const auto vote = desks.Send(D, start, E);
  Check(desks.Send(E, vote, C), saved ? "Steve" : "Shirley");
}

void NewBallot() {
  Desks desks;
  const auto first = desks[A].Propose(kFirst, "Steve");
  const auto late = desks.Send(A, first, B);
  const auto next = desks[A].Retry();
  assert(desks[A].GetStatus().pinned.ballot == 6);
  assert(desks.Send(B, late, A).outgoing.empty());
  assert(desks[A].GetStatus().promises == 1);
  (void)desks.Send(A, next, B);

  const auto other = desks[C].Propose({C, B, D}, "Gale");
  const auto floor = desks.Send(C, other, B);
  assert(desks.Send(B, floor, C).outgoing.empty());
  (void)desks[C].Retry();
  assert(desks[C].GetStatus().pinned.ballot == 8);
}

// A relays E's decision without promising or voting. A already knows
// that the next prepare must clear ballot 5.
void RelayTakesOver() {
  Desks desks;
  const auto first = desks.Start({E, B, C, A, D}, "Steve");
  const auto second = desks.Send(E, first, B);
  const auto notice = desks.Send(B, second, C);

  // D expects the news from A. C cannot raise D's floor directly.
  assert(desks[D].Receive(C, To(notice, A)).ready.empty());
  (void)desks[D].Propose({D, B, C}, "Glen");
  assert(desks[D].GetStatus().pinned.ballot == 4);

  const auto disk = desks.disks[A].image;
  Check(desks.Send(C, notice, A), "Steve");
  assert(desks.disks[A].image == disk);
  assert(desks[A].GetStatus().pinned.ballot == 0);

  const auto next = desks.Start(kFirst, "Shirley");
  assert(next.route.ballot == 6);

  const auto hop = desks.Send(A, next, B);
  const auto again = desks.Send(B, hop, C);
  assert(again.ready.empty());
  Check(desks.Send(C, again, D), "Steve");
}

// B turns down A's prepare for ballot 1 after promising 14 to D.
Step Refuse(Desks& desks, const Step& prepare) {
  (void)desks[D].Propose({D, B, C}, "Shirley");
  (void)desks[D].Retry();
  (void)desks.Send(D, desks[D].Retry(), B);
  assert(desks[B].GetStatus().pinned.ballot == 14);

  return desks.Send(A, prepare, B);
}

// A has already started 6 by the time B's answer arrives.
void LateRefusal() {
  Desks desks;
  const auto refusal = Refuse(desks, desks[A].Propose(kFirst, "Steve"));
  (void)desks[A].Retry();

  const auto disk = desks.disks[A].image;
  assert(desks.Send(B, refusal, A).outgoing.empty());
  assert(desks.disks[A].image == disk);
  assert(desks[A].GetStatus().pinned.ballot == 6);

  const auto next = desks[A].Retry();
  assert(desks[A].GetStatus().pinned.ballot == 16);
  assert(desks.Send(A, next, B).outgoing.size() == 1);
  assert(desks[B].GetStatus().pinned.ballot == 16);
}

// If B refuses the current prepare, an earlier promise from B cannot
// revive it. A can start over on a path that skips B and D.
void CurrentRefusal() {
  Desks desks;
  const auto start = desks[A].Propose(kFirst, "Steve");
  const auto late = desks.Send(A, start, B);
  const auto refusal = Refuse(desks, start);
  (void)desks.Send(B, refusal, A);
  (void)desks.Send(B, late, A);
  assert(desks[A].GetStatus().promises == 1);

  const auto next = desks.Start({A, C, E}, "Steve");
  assert(next.route.ballot == 16);
}

// Only the refusal for the current path can stop the prepare.
void DifferentPath() {
  Desks desks;
  const auto refusal = Refuse(desks, desks[A].Propose(kFirst, "Steve"));
  const auto start = desks[A].Propose({A, C, E}, "Steve");
  (void)desks.Send(B, refusal, A);

  const auto left = desks.Send(A, start, C);
  const auto right = desks.Send(A, start, E);
  assert(desks.Send(C, left, A).outgoing.empty());
  const auto first = desks.Send(E, right, A);
  assert(first.route.ballot == 6);

  const auto second = desks.Send(A, first, C);
  Check(desks.Send(C, second, E), "Steve");

  (void)desks[A].Propose(kFirst, "Gale");
  assert(desks[A].GetStatus().pinned.ballot == 16);
}

// Cut the power on either side of each of six writes: three promises,
// then three votes. Losing a write cannot release its packet or result.
void PowerCut(size_t stop, bool published) {
  Desks desks;
  size_t writes = 0;
  for (Peer peer : {A, B, C}) {
    auto& store = desks.disks[peer];
    store.publish = [&, peer](std::string image) {
      Reject<Stopped>([&] { (void)desks[peer].Retry(); });
      if (++writes != stop || published) {
        desks.disks[peer].image = std::move(image);
      }
      if (writes == stop) {
        throw std::runtime_error("Power cut");
      }
    };
  }

  Reject<std::runtime_error>([&] {
    const auto first = desks.Start(kFirst, "Steve");
    const auto second = desks.Send(A, first, B);
    (void)desks.Send(B, second, C);
  });
  assert(writes == stop);
  const auto stopped = (stop - 1) % 3;
  Reject<Stopped>([&] { (void)desks[stopped].GetStatus(); });
  for (Peer peer : {A, B, C}) {
    desks.disks[peer].publish = {};
    desks.Restart(peer);
    const auto status = desks[peer].GetStatus();
    const auto saves = stop - (published ? 0 : 1);
    assert(status.pinned.ballot == (saves > peer ? 1 : 0));
    assert(status.accepted == (saves > 3 + peer ? 1 : 0));
    assert(!status.delivered);
  }

  const auto retry = desks[A].Retry();
  const auto first = retry.outgoing.empty() ? desks.Start(kFirst, "Steve") : retry;
  const auto second = desks.Send(A, first, B);
  Check(desks.Send(B, second, C), "Steve");
}

void OnePeer() {
  Notebook disk;
  auto peer = Unicast::Create({"book", A, 1}, disk);
  const auto won = peer.Propose({A}, "");
  Check(won, "");
  assert(won.outgoing.empty() && peer.Retry().ready.empty());
  assert(peer.Propose({A}, "Glen").ready.empty());
}

}  // namespace
}  // namespace quorumkit::paxos::ring

int main() {
  namespace ring = quorumkit::paxos::ring;
  ring::Shortcut();
  ring::Takeover();
  ring::ThirdVote(false);
  ring::ThirdVote(true);
  ring::NewBallot();
  ring::RelayTakesOver();
  ring::LateRefusal();
  ring::CurrentRefusal();
  ring::DifferentPath();
  ring::OnePeer();

  for (size_t save = 1; save <= 6; ++save) {
    ring::PowerCut(save, false);
    ring::PowerCut(save, true);
  }
}
