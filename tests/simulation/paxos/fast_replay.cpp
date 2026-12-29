#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include "../../cpp/paxos/notebook.hpp"
#include "quorumkit/paxos/fast/drawing.hpp"
#include "reader.hpp"

namespace quorumkit::paxos::test {
namespace {

// Did E's save matter if nobody heard about it? Reopen every voter
// before recovering. Read each saved image and the votes on the wire
// without the driver's codecs. Compare both decisions even after the
// second round has overwritten the first. See Fast Paxos, Figure 2.
using Captions = std::array<std::string, 5>;
using Three = std::array<Peer, 3>;
constexpr std::string_view kSteve = "Steve";
constexpr std::string_view kShirley = "Shirley";
constexpr std::array kCaptions{kSteve, kShirley};

// A's first vote. The last eight bytes hold Adler-32 over the preceding
// 51 bytes. Check it with Python's zlib.adler32.
constexpr char kImage[] =
    "\0\0\0\x09"
    "FastDisk1"
    "\0\0\0\x04"
    "book\x05\x03\x03\x04\0"
    "\0\0\0\0\0\0\0\1\0\0\0\0\0\0\0\1\0\0\0\5Steve\0\0\0\0\xce\x1c\x07\x20";

Reader Open(std::string_view bytes, std::string_view version, Peer peer) {
  Check(bytes.size() >= 8, "Missing checksum");
  const auto body = bytes.substr(0, bytes.size() - 8);
  Check(Reader(bytes.substr(body.size())).Integer(8) == Reader::Checksum(body), "Bad checksum");

  Reader in(body);
  Check(in.Bytes() == version && in.Bytes() == "book", "Wrong drawing");
  Check(in.Integer(4) == 0x05030304 && in.Integer(1) == peer, "Wrong policy or voter");
  return in;
}

// Only Steve and Shirley are captions here. Use an empty string for a missing vote.
struct History {
  std::array<Ballot, 5> promises{};
  Captions fast;
  Captions classic;
  Ballot recovery = 0;
  std::string proposal;

  void Save(Peer peer, std::string_view bytes) {
    auto in = Open(bytes, "FastDisk1", peer);
    const auto floor = in.Integer(8);
    const auto round = in.Integer(8);
    const auto name = round == 0 ? std::string_view{} : in.Bytes();
    Check(in.Empty() && floor >= promises[peer] && floor >= round, "Promise went backwards");
    Check(round == 0 || name == kSteve || name == kShirley, "Unproposed name");

    if (round == 0) {
      Check(fast[peer].empty() && classic[peer].empty(), "Missing saved vote");
    } else if (round == 1) {
      if (floor == 1 && fast[peer].empty()) {
        fast[peer] = name;
      }
      Check(classic[peer].empty() && fast[peer] == name, "Fast vote changed");
    } else {
      Check(round == recovery && name == proposal, "Wrong recovery vote");
      classic[peer] = name;
    }
    promises[peer] = floor;
  }

  void PacketFrom(Peer peer, const Packet& packet) const {
    auto in = Open(packet.bytes, "Fast1", peer);
    const auto kind = in.Integer(1);
    const auto round = in.Integer(8);
    Check(round == 1 || (recovery && round == recovery), "Unexpected round");
    const auto owner = (round - 1) / 2;
    Check(packet.to < 5 && packet.to != peer, "Wrong destination");
    if (kind == 1) {
      Check(packet.to == owner && promises[peer] == round, "Unbacked promise");
      const auto old = in.Integer(8);
      Check(old == (fast[peer].empty() ? 0u : 1u), "Wrong previous round");
      if (old != 0) {
        Check(in.Bytes() == fast[peer], "Promise changed a name");
      }
    } else if (kind == 5) {
      const auto& votes = round == 1 ? fast : classic;
      Check(!votes[peer].empty() && in.Bytes() == votes[peer], "Reply before save");
    } else {
      Check(peer == owner && promises[peer] == round, "Missing owner's promise");
      if (kind == 4) {
        Check(round == recovery && in.Bytes() == proposal, "Wrong invitation");
      } else {
        Check(kind == 0 || (kind == 3 && round == 1), "Unexpected invitation");
      }
    }
    Check(in.Empty(), "Trailing packet bytes");
  }

  void Receipt(std::string_view name) const {
    Check(!name.empty() && std::count(classic.begin(), classic.end(), name) >= 3, "Receipt before three saves");
    for (auto caption : kCaptions) {
      Check(std::count(fast.begin(), fast.end(), caption) < 4 || caption == name, "Two captions chosen");
    }
  }
};

// Complete the three reports with every pair of possible votes. A
// unanimous highest round also fixes a name when it cannot have won.
std::string Predict(const Captions& fast, Three heard, std::string_view fresh) {
  const auto& a = fast[heard[0]];
  const auto& b = fast[heard[1]];
  const auto& c = fast[heard[2]];
  for (auto caption : kCaptions) {
    const std::array<std::string_view, 3> reports{a, b, c};
    const auto blank = std::count(reports.begin(), reports.end(), "");
    const auto same = std::count(reports.begin(), reports.end(), caption);
    if (same > 0 && same + blank == 3) {
      return std::string(caption);
    }

    for (auto x : {kSteve, kShirley, std::string_view{}}) {
      for (auto y : {kSteve, kShirley, std::string_view{}}) {
        const std::array<std::string_view, 5> votes{a, b, c, x, y};
        if (std::count(votes.begin(), votes.end(), caption) >= 4) {
          return std::string(caption);
        }
      }
    }
  }
  return std::string(fresh);
}

struct Desks {
  History history;
  std::array<DrawingStore, 5> disks;
  std::array<std::optional<fast::Drawing>, 5> peers;

  static fast::Group Cover(Peer peer) { return {"book", peer, {5, 3, 3, 4}}; }

  Desks() {
    for (Peer peer = 0; peer < 5; ++peer) {
      disks[peer].publish = [this, peer](std::string bytes) {
        history.Save(peer, bytes);
        disks[peer].image = std::move(bytes);
      };
      peers[peer].emplace(fast::Drawing::Create(Cover(peer), disks[peer]));
    }
  }

  fast::Step Observe(Peer sender, fast::Step step) const {
    for (const auto& packet : step.outgoing) {
      history.PacketFrom(sender, packet);
    }
    for (const auto& result : step.ready) {
      Check(result.slot == 1 && result.command && !result.barrier, "Wrong receipt");
      history.Receipt(*result.command);
    }
    return step;
  }

  fast::Step Send(Peer from, const fast::Step& step, Peer to) {
    return Observe(to, peers[to]->Receive(from, To(step, to)));
  }

  fast::Step Prepare(Three heard, fast::Step start) {
    const auto [owner, left, right] = heard;
    auto ask = Observe(owner, std::move(start));
    const auto first = Send(owner, ask, left);
    const auto second = Send(owner, ask, right);
    assert(Send(left, first, owner).outgoing.empty());
    assert(Send(left, first, owner).outgoing.empty());
    return Send(right, second, owner);
  }

  void Race(const Captions& captions) {
    const auto invite = Prepare({0, 1, 2}, peers[0]->OpenFast());
    for (Peer peer = 0; peer < 5; ++peer) {
      if (peer != 0) {
        Send(0, invite, peer);
      }
      if (!captions[peer].empty()) {
        const auto saved = Observe(peer, peers[peer]->Propose(1, captions[peer]));
        Check(saved.outgoing.size() == 4 && saved.ready.empty(), "Unexpected direct reply");
      }
      if (peer == 0 && captions[0] == kSteve) {
        Check(*disks[0].image == std::string_view(kImage, sizeof kImage - 1), "Wrong disk bytes");
      }
      peers[peer].reset();
    }
    Check(captions == history.fast, "Lost direct proposal");
  }

  void Recover(Three heard, std::string_view fresh) {
    const auto [owner, left, right] = heard;
    for (Peer peer : heard) {
      peers[peer].emplace(fast::Drawing::Reopen(Cover(peer), disks[peer]));
    }
    history.recovery = 2 * (owner + 1);
    history.proposal = Predict(history.fast, heard, fresh);

    const auto proposal = Prepare(heard, peers[owner]->Recover(fresh));
    const auto a = Send(owner, proposal, left);
    const auto b = Send(owner, proposal, right);
    assert(Send(left, a, owner).ready.empty());
    assert(Send(left, a, owner).ready.empty());
    const auto learned = Send(right, b, owner);
    Check(learned.ready.size() == 1 && learned.ready.front().command == history.proposal, "Missing decision");
    assert(Send(right, b, owner).ready.empty());
  }
};

// Give the observer a faulty test driver’s answers. Keep a legal response
// beside each failure. Test a forgotten vote with a real old image.
template <class Action>
void RejectHistory(std::string_view expected, Action action) {
  try {
    action();
  } catch (const std::runtime_error& error) {
    Check(error.what() == expected, "Unexpected history failure");
    return;
  }
  throw std::logic_error("Observer missed a bad drawing");
}

void Controls() {
  Desks desks;
  const auto invitation = desks.Prepare({0, 1, 2}, desks.peers[0]->OpenFast());
  const auto old = *desks.disks[0].image;
  const auto before = desks.history;
  const auto vote = desks.Observe(0, desks.peers[0]->Propose(1, kSteve));
  RejectHistory("Reply before save", [&] { before.PacketFrom(0, vote.outgoing.at(0)); });
  RejectHistory("Missing saved vote", [&] { desks.history.Save(0, old); });

  for (Peer peer : {1, 2, 3, 4}) {
    desks.Send(0, invitation, peer);
    desks.Observe(peer, desks.peers[peer]->Propose(1, peer == 4 ? kShirley : kSteve));
  }
  auto& history = desks.history;
  history.classic = {"Steve", "Steve", "", "", ""};
  RejectHistory("Receipt before three saves", [&] { history.Receipt(kSteve); });
  history.classic[2] = kSteve;
  history.Receipt(kSteve);
  history.classic = {"Shirley", "Shirley", "Shirley", "", ""};
  RejectHistory("Two captions chosen", [&] { history.Receipt(kShirley); });
}

void Replay() {
  int recoveries = 0;
  int hidden = 0;
  for (int image = 0; image < 243; ++image) {
    Captions captions;
    int remaining = image;
    for (auto& name : captions) {
      const int choice = remaining % 3;
      remaining /= 3;
      if (choice != 0) {
        name = kCaptions[choice - 1];
      }
    }
    for (Peer a = 0; a < 5; ++a) {
      for (Peer b = a + 1; b < 5; ++b) {
        for (Peer c = b + 1; c < 5; ++c) {
          for (auto fresh : kCaptions) {
            Desks desks;
            desks.Race(captions);
            desks.Recover({a, b, c}, fresh);
            ++recoveries;
            if (std::count(captions.begin(), captions.end(), desks.history.proposal) >= 4) {
              ++hidden;
            }
          }
        }
      }
    }
  }
  assert(recoveries == 4860 && hidden == 440);
  std::cout << "recoveries=" << recoveries << " hidden decisions=" << hidden << '\n';
}

}  // namespace
}  // namespace quorumkit::paxos::test

int main() {
  quorumkit::paxos::test::Controls();
  quorumkit::paxos::test::Replay();
}
