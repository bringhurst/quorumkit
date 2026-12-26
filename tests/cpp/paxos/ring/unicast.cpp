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

struct Shop {
  std::array<Notebook, 5> disks;
  std::array<std::optional<Unicast>, 5> peers;

  Shop() {
    for (Peer i = 0; i < peers.size(); ++i) {
      peers[i].emplace(Unicast::Create({"moon", i, 5}, disks[i]));
    }
  }

  Unicast& operator[](Peer i) { return peers.at(i).value(); }

  void Restart(Peer i) {
    peers[i].reset();
    peers[i].emplace(Unicast::Reopen({"moon", i, 5}, disks[i]));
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
  Shop shop;
  const auto first = shop.Start(kFirst, "Steve");
  assert(first.passed == Path{A} && first.route.path == kFirst);
  assert(shop[C].Receive(A, To(first, B)).outgoing.empty());
  assert(shop[B].Receive(D, To(first, B)).outgoing.empty());
  assert(shop[B].Receive(UINT64_MAX, To(first, B)).outgoing.empty());
  assert(shop[C].GetStatus().accepted == 0);

  const auto second = shop.Send(A, first, B);
  assert((second.passed == Path{A, B}));
  assert(shop[C].Receive(A, To(second, C)).outgoing.empty());
  shop.Restart(B);
  assert(shop[B].GetStatus().pinned == first.route);
  shop.disks[B].publish = [](std::string) { throw std::logic_error("B saved twice"); };
  shop.Restart(A);
  const auto retry = shop[A].Retry();
  assert(To(retry, B) == To(first, B));
  assert(To(shop.Send(A, retry, B), C) == To(second, C));

  const auto won = shop.Send(B, second, C);
  Check(won, "Steve");
  assert((won.passed == Path{A, B, C}));
  const auto duplicate = shop.Send(B, second, C);
  assert(duplicate.ready.empty() && To(duplicate, D) == To(won, D));
  assert(shop[E].Receive(C, To(won, D)).ready.empty());

  // D takes its time. C can still repeat the decision after a restart.
  shop.Restart(C);
  const auto again = shop.Send(B, second, C);
  Check(again, "Steve");
  assert(To(again, D) == To(won, D));
  auto notice = won;
  Peer from = C;
  for (Peer to : {D, E, A, B}) {
    notice = shop.Send(from, notice, to);
    Check(notice, "Steve");
    assert(notice.passed == won.passed && notice.route == won.route);
    from = to;
  }
  assert(notice.outgoing.empty());
  assert(shop[D].GetStatus().accepted == 0 && shop[E].GetStatus().accepted == 0);
}

void Takeover() {
  Shop shop;
  const auto first = shop.Start(kFirst, "Steve");
  const auto second = shop.Send(A, first, B);
  shop.peers[B].reset();
  const auto late = shop.Send(B, second, C);
  Check(late, "Steve");

  const auto next = shop.Start(kSecond, "Shirley");
  assert(next.route.ballot == 6 && next.route.path == kSecond);
  assert(shop[D].Receive(A, To(first, B)).outgoing.empty());
  const auto vote = shop.Send(A, next, D);
  const auto won = shop.Send(D, vote, E);
  Check(won, "Steve");
  assert((won.passed == Path{A, D, E}));

  // The two announcements use different paths. Each visits A once.
  const auto old = shop.Send(C, late, D);
  Check(old, "Steve");
  const auto relay = shop.Send(D, old, E);
  assert(relay.ready.empty() && relay.route.ballot == 1);
  Check(shop.Send(E, relay, A), "Steve");
  const auto current = shop.Send(E, won, C);
  assert(current.ready.empty());
  assert(shop.Send(C, current, A).ready.empty());
  assert(shop[A].GetStatus().pinned == next.route);
}

// D asks D, E and C. Steve can lose if only A and B voted. The third
// save forces D to pick Steve even if nobody saw the announcement.
void ThirdVote(bool saved) {
  Shop shop;
  const auto first = shop.Start(kFirst, "Steve");
  const auto second = shop.Send(A, first, B);
  if (saved) {
    (void)shop.Send(B, second, C);
  }
  shop.Restart(C);

  const auto start = shop.Start({D, E, C}, "Shirley");
  assert(shop.Send(B, second, C).outgoing.empty());
  const auto vote = shop.Send(D, start, E);
  Check(shop.Send(E, vote, C), saved ? "Steve" : "Shirley");
}

void NewBallot() {
  Shop shop;
  const auto first = shop[A].Propose(kFirst, "Steve");
  const auto late = shop.Send(A, first, B);
  const auto next = shop[A].Retry();
  assert(shop[A].GetStatus().pinned.ballot == 6);
  assert(shop.Send(B, late, A).outgoing.empty());
  assert(shop[A].GetStatus().promises == 1);
  (void)shop.Send(A, next, B);

  const auto other = shop[C].Propose({C, B, D}, "Ada");
  const auto floor = shop.Send(C, other, B);
  assert(shop.Send(B, floor, C).outgoing.empty());
  (void)shop[C].Retry();
  assert(shop[C].GetStatus().pinned.ballot == 8);
}

// A relays E's decision without promising or voting. A already knows
// that the next prepare must clear ballot 5.
void RelayTakesOver() {
  Shop shop;
  const auto first = shop.Start({E, B, C, A, D}, "Steve");
  const auto second = shop.Send(E, first, B);
  const auto notice = shop.Send(B, second, C);

  // D expects the news from A. C cannot raise D's floor directly.
  assert(shop[D].Receive(C, To(notice, A)).ready.empty());
  (void)shop[D].Propose({D, B, C}, "Bo");
  assert(shop[D].GetStatus().pinned.ballot == 4);

  const auto disk = shop.disks[A].image;
  Check(shop.Send(C, notice, A), "Steve");
  assert(shop.disks[A].image == disk);
  assert(shop[A].GetStatus().pinned.ballot == 0);

  const auto next = shop.Start(kFirst, "Shirley");
  assert(next.route.ballot == 6);

  const auto hop = shop.Send(A, next, B);
  const auto again = shop.Send(B, hop, C);
  assert(again.ready.empty());
  Check(shop.Send(C, again, D), "Steve");
}

// B turns down A's prepare for ballot 1 after promising 14 to D.
Step Refuse(Shop& shop, const Step& prepare) {
  (void)shop[D].Propose({D, B, C}, "Shirley");
  (void)shop[D].Retry();
  (void)shop.Send(D, shop[D].Retry(), B);
  assert(shop[B].GetStatus().pinned.ballot == 14);

  return shop.Send(A, prepare, B);
}

// A has already started 6 by the time B's answer arrives.
void LateRefusal() {
  Shop shop;
  const auto refusal = Refuse(shop, shop[A].Propose(kFirst, "Steve"));
  (void)shop[A].Retry();

  const auto disk = shop.disks[A].image;
  assert(shop.Send(B, refusal, A).outgoing.empty());
  assert(shop.disks[A].image == disk);
  assert(shop[A].GetStatus().pinned.ballot == 6);

  const auto next = shop[A].Retry();
  assert(shop[A].GetStatus().pinned.ballot == 16);
  assert(shop.Send(A, next, B).outgoing.size() == 1);
  assert(shop[B].GetStatus().pinned.ballot == 16);
}

// If B refuses the current prepare, an earlier promise from B cannot
// revive it. A can start over on a path that skips B and D.
void CurrentRefusal() {
  Shop shop;
  const auto start = shop[A].Propose(kFirst, "Steve");
  const auto late = shop.Send(A, start, B);
  const auto refusal = Refuse(shop, start);
  (void)shop.Send(B, refusal, A);
  (void)shop.Send(B, late, A);
  assert(shop[A].GetStatus().promises == 1);

  const auto next = shop.Start({A, C, E}, "Steve");
  assert(next.route.ballot == 16);
}

// Only the refusal for the current path can stop the prepare.
void DifferentPath() {
  Shop shop;
  const auto refusal = Refuse(shop, shop[A].Propose(kFirst, "Steve"));
  const auto start = shop[A].Propose({A, C, E}, "Steve");
  (void)shop.Send(B, refusal, A);

  const auto left = shop.Send(A, start, C);
  const auto right = shop.Send(A, start, E);
  assert(shop.Send(C, left, A).outgoing.empty());
  const auto first = shop.Send(E, right, A);
  assert(first.route.ballot == 6);

  const auto second = shop.Send(A, first, C);
  Check(shop.Send(C, second, E), "Steve");

  (void)shop[A].Propose(kFirst, "Ada");
  assert(shop[A].GetStatus().pinned.ballot == 16);
}

// Cut the power on either side of each of six writes: three promises,
// then three votes. Losing a write cannot release its packet or result.
void PowerCut(size_t stop, bool published) {
  Shop shop;
  size_t writes = 0;
  for (Peer peer : {A, B, C}) {
    auto& store = shop.disks[peer];
    store.publish = [&, peer](std::string image) {
      Reject<Stopped>([&] { (void)shop[peer].Retry(); });
      if (++writes != stop || published) {
        shop.disks[peer].image = std::move(image);
      }
      if (writes == stop) {
        throw std::runtime_error("Power cut");
      }
    };
  }

  Reject<std::runtime_error>([&] {
    const auto first = shop.Start(kFirst, "Steve");
    const auto second = shop.Send(A, first, B);
    (void)shop.Send(B, second, C);
  });
  assert(writes == stop);
  const auto stopped = (stop - 1) % 3;
  Reject<Stopped>([&] { (void)shop[stopped].GetStatus(); });
  for (Peer peer : {A, B, C}) {
    shop.disks[peer].publish = {};
    shop.Restart(peer);
    const auto status = shop[peer].GetStatus();
    const auto saves = stop - (published ? 0 : 1);
    assert(status.pinned.ballot == (saves > peer ? 1 : 0));
    assert(status.accepted == (saves > 3 + peer ? 1 : 0));
    assert(!status.delivered);
  }

  const auto retry = shop[A].Retry();
  const auto first = retry.outgoing.empty() ? shop.Start(kFirst, "Steve") : retry;
  const auto second = shop.Send(A, first, B);
  Check(shop.Send(B, second, C), "Steve");
}

void OnePeer() {
  Notebook disk;
  auto peer = Unicast::Create({"moon", A, 1}, disk);
  const auto won = peer.Propose({A}, "");
  Check(won, "");
  assert(won.outgoing.empty() && peer.Retry().ready.empty());
  assert(peer.Propose({A}, "Bo").ready.empty());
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
