#include <algorithm>
#include <array>
#include <cassert>
#include <compare>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "explore.hpp"

namespace quorumkit::paxos::test {
namespace {

// A sends Steve to B. C wants to sell Shirley. Can a packet from A
// finish the voting trip that C started? Try both orders at B. Follow
// the saves independently of the announcement in Ring Paxos, section
// 4.3, Algorithm 3. The fixed routes are ABC and CBA. B ends both votes.
enum class Fault { kNone, kForwardFirst, kSplice, kIgnoreReport };
enum class Name { kEmpty, kSteve, kShirley };
enum class Kind { kPrepare, kPromise, kVote, kAnnounce, kRelay };
enum class Phase { kIdle, kWaiting, kSpent };

struct Packet {
  Kind kind;
  int owner;  // Peer 0 owns ballot 1. Peer 2 owns ballot 3.
  Name name = Name::kEmpty;

  auto operator<=>(const Packet&) const = default;
};

struct Disk {
  int promise = 0;  // Each ballot pins exactly one route in this graph.
  int accepted = 0;
  Name vote = Name::kEmpty;

  auto operator<=>(const Disk&) const = default;
};

struct History {
  Name first = Name::kEmpty;
  Name last = Name::kEmpty;
  Name announced = Name::kEmpty;

  auto operator<=>(const History&) const = default;
};

struct State {
  std::array<Disk, 3> disks{};
  std::array<Phase, 2> phase{};
  std::vector<Packet> mail;
  bool cut = false;
  bool lost = false;
  bool copied = false;

  // The observer remembers both voting trips after B overwrites a vote.
  // Each learner can see one announcement from each ballot.
  std::array<History, 2> history{};
  std::array<std::array<Name, 3>, 2> heard{};

  auto operator<=>(const State&) const = default;
};

std::string Door(int peer) { return std::string(1, 'A' + peer); }

std::string Describe(Packet packet) {
  const auto owner = Door(packet.owner);
  const auto relay = Door(2 - packet.owner);
  switch (packet.kind) {
    case Kind::kPrepare:
      return "prepare " + owner + " at B";
    case Kind::kPromise:
      return "promise from B at " + owner;
    case Kind::kVote:
      return "vote from " + owner + " at B";
    case Kind::kAnnounce:
      return "announcement from B at " + relay;
    case Kind::kRelay:
      return "relay from " + relay + " at " + owner;
  }
  throw std::logic_error("Unknown ring packet");
}

void Send(State& state, Packet packet) {
  state.mail.push_back(packet);
  std::sort(state.mail.begin(), state.mail.end());
}

class Model {
 public:
  explicit Model(Fault fault) : fault_(fault) {}

  std::string Check(const State& state) const {
    assert(state.mail.size() <= 3);
    Name chosen = Name::kEmpty;
    for (int round : {0, 1}) {
      const auto& votes = state.history[round];
      if (votes.announced != Name::kEmpty && (votes.first != votes.announced || votes.last != votes.announced)) {
        return "announcement without both saves on its route";
      }
      for (const auto name : state.heard[round]) {
        if (name != Name::kEmpty && name != votes.announced) {
          return "relay without an announcement";
        }
      }

      // The second save makes a choice even if the announcement never
      // leaves B. A crash can separate those two events.
      if (votes.first != Name::kEmpty && votes.first == votes.last) {
        if (chosen != Name::kEmpty && chosen != votes.first) {
          return "two names chosen";
        }
        chosen = votes.first;
      }
    }
    return {};
  }

  template <class Emit>
  void Expand(const State& state, Emit emit) const {
    for (int owner : {0, 2}) {
      if (state.phase[owner / 2] != Phase::kIdle) {
        continue;
      }
      auto next = state;
      next.phase[owner / 2] = Phase::kSpent;
      Save(next, owner, "start " + Door(owner), {Kind::kPrepare, owner}, emit);
    }

    for (size_t i = 0; i < state.mail.size(); ++i) {
      const auto packet = state.mail[i];
      if (i && packet == state.mail[i - 1]) {
        continue;
      }
      const auto event = Describe(packet);
      if (!state.copied) {
        auto copy = state;
        copy.copied = true;
        Send(copy, packet);
        emit("duplicate " + event, std::move(copy));
      }

      auto next = state;
      next.mail.erase(next.mail.begin() + i);
      if (!state.lost) {
        auto lost = next;
        lost.lost = true;
        emit("drop " + event, std::move(lost));
      }
      Deliver(std::move(next), packet, event, emit);
    }
  }

 private:
  static void Publish(State& state, Packet packet) {
    const int round = packet.owner / 2;
    if (packet.kind == Kind::kPrepare) {
      state.phase[round] = Phase::kWaiting;
    }
    if (packet.kind == Kind::kAnnounce) {
      state.history[round].announced = packet.name;
    }
    Send(state, packet);
  }

  // Each call makes one save. Restart spends the owner's attempt and
  // loses the outgoing packet. The mail already in flight stays put.
  template <class Emit>
  void Save(State state, int peer, const std::string& event, Packet packet, Emit emit) const {
    if (!state.cut) {
      auto before = state;
      before.cut = true;
      if (fault_ == Fault::kForwardFirst && packet.kind == Kind::kVote) {
        Publish(before, packet);
      }
      emit(event + ", restart before save", std::move(before));
    }

    const auto round = packet.owner / 2;
    auto& disk = state.disks[peer];
    disk.promise = packet.owner + 1;
    if (packet.kind == Kind::kVote || packet.kind == Kind::kAnnounce) {
      disk.accepted = disk.promise;
      disk.vote = packet.name;
      auto& history = state.history[round];
      if (peer == 1) {
        history.last = disk.vote;
      } else {
        history.first = disk.vote;
      }
    }

    if (!state.cut) {
      auto after = state;
      after.cut = true;
      emit(event + ", restart after save", std::move(after));
    }
    Publish(state, packet);
    emit(event, std::move(state));
  }

  template <class Emit>
  void Deliver(State state, Packet packet, const std::string& event, Emit emit) const {
    const auto [kind, owner, name] = packet;
    const auto round = owner / 2;
    const auto voter = state.disks[1];
    switch (kind) {
      case Kind::kPrepare:
        if (voter.promise < owner + 1) {
          Save(state, 1, event, {Kind::kPromise, owner, voter.vote}, emit);
          return;
        }
        break;
      case Kind::kPromise:
        if (state.phase[round] == Phase::kWaiting) {
          state.phase[round] = Phase::kSpent;
          const auto fresh = owner == 0 ? Name::kSteve : Name::kShirley;
          const auto selected = name == Name::kEmpty || fault_ == Fault::kIgnoreReport ? fresh : name;
          Save(state, owner, event, {Kind::kVote, owner, selected}, emit);
          return;
        }
        break;
      case Kind::kVote:
        if (voter.promise == owner + 1 || (fault_ == Fault::kSplice && voter.promise > owner + 1)) {
          const auto pinned = voter.promise - 1;
          if (voter.accepted < voter.promise) {
            Save(state, 1, event, {Kind::kAnnounce, pinned, name}, emit);
            return;
          }
          if (voter.vote == name) {
            Publish(state, {Kind::kAnnounce, pinned, name});
          }
        }
        break;
      case Kind::kAnnounce:
        state.heard[round][2 - owner] = name;
        Send(state, {Kind::kRelay, owner, name});
        break;
      case Kind::kRelay:
        state.heard[round][owner] = name;
        break;
    }
    emit(event, std::move(state));
  }

  Fault fault_;
};

void Drawing(Fault fault, const std::string& failure) {
  const auto result = simulation::Explore(State{}, Model(fault), 500000);
  result.Print("ring");
  assert(result.cutoffs == 0 && result.failure == failure);
  if (fault == Fault::kNone) {
    assert(result.states == 1957 && result.transitions == 5495);
    assert(result.terminals == 195 && result.depth == 14);
  }
}

}  // namespace
}  // namespace quorumkit::paxos::test

int main() {
  using quorumkit::paxos::test::Drawing;
  using quorumkit::paxos::test::Fault;
  Drawing(Fault::kNone, "");
  Drawing(Fault::kForwardFirst, "announcement without both saves on its route");
  Drawing(Fault::kSplice, "announcement without both saves on its route");
  Drawing(Fault::kIgnoreReport, "two names chosen");
}
