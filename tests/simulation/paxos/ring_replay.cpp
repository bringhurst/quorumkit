#include <array>
#include <cassert>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include "../../cpp/paxos/notebook.hpp"
#include "quorumkit/paxos/ring/unicast.hpp"
#include "reader.hpp"

namespace quorumkit::paxos::test {
namespace {

// Which event stops each bad trace in ring.cpp? Play the same inputs
// against the C++ peer. Read the bytes that reached disk, including the
// last save before a power cut. Check each hop against that history.
constexpr Peer A = 0, B = 1, C = 2;
constexpr std::string_view kABC("\0\1\2", 3);
constexpr std::string_view kCBA("\2\1\0", 3);

Reader Open(std::string_view bytes, std::string_view version, Peer peer) {
  Check(bytes.size() >= 8, "Missing checksum");
  const auto body = bytes.substr(0, bytes.size() - 8);
  Check(Reader(bytes.substr(body.size())).Integer(8) == Reader::Checksum(body), "Bad checksum");

  Reader in(body);
  Check(in.Bytes() == version && in.Bytes() == "moon", "Wrong group");
  Check(in.Integer(1) == 3 && in.Integer(1) == peer, "Wrong ring peer");
  return in;
}

Ballot Route(Reader& in) {
  const auto ballot = in.Integer(8);
  const auto path = in.Take(in.Integer(1));
  Check((ballot == 1 && path == kABC) || (ballot == 3 && path == kCBA), "Unexpected voting path");
  return ballot;
}

struct History {
  std::map<std::pair<Ballot, Peer>, std::string> votes;

  void Saved(Peer peer, std::string_view image) {
    auto in = Open(image, "RingDisk1", peer);
    const auto pinned = Route(in);
    const auto ballot = in.Integer(8);
    if (ballot != 0) {
      const auto name = in.Bytes();
      if (ballot == pinned) {
        const auto [it, fresh] = votes.emplace(std::make_pair(ballot, peer), name);
        Check(fresh || it->second == name, "Voter changed a vote");
      } else {
        Check(ballot < pinned && votes.at({ballot, peer}) == name, "Promise changed an old vote");
      }
    }
    Check(in.Empty(), "Trailing disk bytes");
  }

  void Hop(Peer sender, const Packet& packet) const {
    auto in = Open(packet.bytes, "Ring1", sender);
    const auto kind = in.Integer(1);
    const auto ballot = Route(in);
    const auto path = ballot == 1 ? kABC : kCBA;
    const auto first = static_cast<Peer>(path[0]);
    const auto relay = static_cast<Peer>(path[2]);
    if (kind == 0) {
      Check(sender == first && packet.to == B && in.Empty(), "Bad prepare");
      return;
    }
    if (kind == 1) {
      Check(sender == B && packet.to == first, "Bad promise");
      const auto prior = in.Integer(8);
      if (prior != 0) {
        Check(prior < ballot && votes.at({prior, B}) == in.Bytes(), "Unbacked report");
      }
      Check(in.Empty(), "Trailing promise bytes");
      return;
    }

    Check(in.Integer(8) == ballot, "Wrong vote ballot");
    const auto name = in.Bytes();
    const auto prefix = in.Take(in.Integer(1));
    Check(in.Empty(), "Trailing hop bytes");
    if (kind == 2) {
      Check(prefix == path.substr(0, 1) && sender == first && packet.to == B, "Bad first hop");
    } else {
      Check(kind == 3 && prefix == path.substr(0, 2), "Bad announcement");
      Check((sender == B && packet.to == relay) || (sender == relay && packet.to == first), "Bad relay");
    }

    for (unsigned char peer : prefix) {
      const auto it = votes.find({ballot, peer});
      Check(it != votes.end() && it->second == name, "Missing vote behind a hop");
    }
  }
};

struct Drawing {
  std::array<DrawingStore, 3> disks;
  std::array<std::optional<ring::Unicast>, 3> peers;
  History history;
  std::optional<Peer> fail;
  bool publish = false;

  Drawing() {
    for (Peer peer : {A, B, C}) {
      peers[peer].emplace(ring::Unicast::Create({"moon", peer, 3}, disks[peer]));
      disks[peer].publish = [this, peer](std::string image) {
        if (fail != peer || publish) {
          disks[peer].image = std::move(image);
          history.Saved(peer, *disks[peer].image);
        }
        if (fail == peer) {
          throw std::runtime_error("Power cut");
        }
      };
    }
  }

  ring::Step Send(Peer sender, const ring::Step& step) {
    assert(step.outgoing.size() == 1);
    const auto& packet = step.outgoing.front();
    history.Hop(sender, packet);
    return peers[packet.to]->Receive(sender, packet.bytes);
  }

  void Cut(Peer sender, const ring::Step& step, bool saved) {
    const auto peer = step.outgoing.at(0).to;
    fail = peer;
    publish = saved;
    try {
      (void)Send(sender, step);
      throw std::logic_error("Expected a power cut");
    } catch (const std::runtime_error& failure) {
      assert(std::string_view(failure.what()) == "Power cut");
    }
    fail.reset();
    peers[peer].reset();
    peers[peer].emplace(ring::Unicast::Reopen({"moon", peer, 3}, disks[peer]));
  }
};

void BeforeSave() {
  Drawing run;
  const auto start = run.peers[A]->Propose({A, B, C}, "Steve");
  const auto promise = run.Send(A, start);
  run.Cut(B, promise, false);
  assert(run.history.votes.empty());
  assert(run.peers[A]->Retry().outgoing.empty());
}

void WrongPrefix() {
  Drawing run;
  const auto first = run.peers[A]->Propose({A, B, C}, "Steve");
  const auto next = run.peers[C]->Propose({C, B, A}, "Shirley");
  const auto promise = run.Send(A, first);
  run.Cut(C, next, true);
  const auto old = run.Send(B, promise);
  const auto stopped = run.Send(A, old);
  assert(stopped.ready.empty() && stopped.outgoing.empty());
  assert(run.history.votes.size() == 1);
}

void LostAnnouncement() {
  Drawing run;
  const auto first = run.peers[A]->Propose({A, B, C}, "Steve");
  const auto next = run.peers[C]->Propose({C, B, A}, "Shirley");
  const auto vote = run.Send(B, run.Send(A, first));
  run.Cut(A, vote, true);
  assert(run.history.votes.at({1, A}) == "Steve" && run.history.votes.at({1, B}) == "Steve");

  const auto adopted = run.Send(B, run.Send(C, next));
  const auto decision = run.Send(C, adopted);
  assert(run.history.votes.at({3, C}) == "Steve" && run.history.votes.at({3, B}) == "Steve");
  const auto relay = run.Send(B, decision);
  const auto last = run.Send(A, relay);
  assert(last.outgoing.empty());
  for (const auto* step : {&decision, &relay, &last}) {
    assert(step->ready.size() == 1 && step->ready.front().command == "Steve");
  }

  // A second observer missed just B's vote in ballot three. Its record
  // of B's vote in ballot one cannot back this announcement.
  run.history.votes.erase({3, B});
  Reject<std::runtime_error>([&] { run.history.Hop(B, decision.outgoing.front()); });
}

}  // namespace
}  // namespace quorumkit::paxos::test

int main() {
  quorumkit::paxos::test::BeforeSave();
  quorumkit::paxos::test::WrongPrefix();
  quorumkit::paxos::test::LostAnnouncement();
}
