#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <compare>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

#include "explore.hpp"

namespace quorumkit::paxos::test {
namespace {

// A and B both think they sold the same drawing. Which two disks must
// agree? Give A ballot one and B ballot two. Each counts itself and asks
// both other doors. Which answer will arrive first in each phase?
// See Paxos Made Simple, sections 2.2 and 2.3.
enum class Fault { kNone, kForgetVote, kReplyFirst };
enum class Phase { kIdle, kPreparing, kVoting, kStopped };
enum class Kind { kPrepare, kPromise, kAccept, kAccepted };
enum class Cut { kNone, kBefore, kAfter };
enum class Name { kNone, kSteve, kShirley };

struct Packet {
  Kind kind;
  int owner;
  int voter;
  Name name = Name::kNone;

  auto operator<=>(const Packet&) const = default;
};

struct Disk {
  int promised = 0;
  int accepted = 0;
  Name name = Name::kNone;

  auto operator<=>(const Disk&) const = default;
};

struct State {
  std::array<Disk, 3> disks{};
  std::array<Phase, 2> phase{};
  std::vector<Packet> mail;
  bool duplicated = false;
  bool dropped = false;
  bool restarted = false;

  // The observer sees each successful save and each receipt. Neither
  // overwritten votes nor power cuts erase these observations.
  std::array<std::array<unsigned, 3>, 2> votes{};
  std::array<Name, 2> printed{};

  auto operator<=>(const State&) const = default;
};

std::string Door(int peer) { return std::string(1, 'A' + peer); }

std::string Describe(Packet packet) {
  const auto owner = Door(packet.owner);
  const auto peer = Door(packet.voter);
  switch (packet.kind) {
    case Kind::kPrepare:
      return "prepare " + owner + " at " + peer;
    case Kind::kPromise:
      return "promise from " + peer + " at " + owner;
    case Kind::kAccept:
      return "accept " + owner + " at " + peer;
    case Kind::kAccepted:
      return "reply from " + peer + " at " + owner;
  }
  throw std::logic_error("Unknown packet");
}

void Send(State& state, Packet packet) {
  state.mail.push_back(packet);
  std::sort(state.mail.begin(), state.mail.end());
}

class Model {
 public:
  explicit Model(Fault fault) : fault_(fault) {}

  std::string Check(const State& state) const {
    Name chosen = Name::kNone;
    for (int owner : {0, 1}) {
      for (Name name : {Name::kSteve, Name::kShirley}) {
        const auto mask = state.votes[owner][static_cast<int>(name)];
        if (std::popcount(mask) >= 2) {
          if (chosen != Name::kNone && chosen != name) {
            return "two names chosen";
          }
          chosen = name;
        } else if (state.printed[owner] == name) {
          return "receipt before two saves";
        }
      }
    }
    return {};
  }

  template <class Emit>
  void Expand(const State& state, Emit emit) const {
    for (int owner : {0, 1}) {
      if (state.phase[owner] == Phase::kIdle && state.disks[owner].promised < owner + 1) {
        Save(
            state, owner, "start " + Door(owner), emit, [=](State& next) { next.disks[owner].promised = owner + 1; },
            [=](State& next, int peer) {
              next.phase[owner] = Phase::kPreparing;
              Send(next, {Kind::kPrepare, owner, peer});
            });
      }
    }

    for (size_t i = 0; i < state.mail.size(); ++i) {
      const auto packet = state.mail[i];
      if (i > 0 && packet == state.mail[i - 1]) {
        continue;  // Removing either copy leaves exactly the same multiset.
      }
      const auto event = Describe(packet);
      if (!state.duplicated) {
        auto copy = state;
        copy.duplicated = true;
        Send(copy, packet);
        emit("duplicate " + event, std::move(copy));
      }

      auto next = state;
      next.mail.erase(next.mail.begin() + i);
      if (!state.dropped) {
        auto lost = next;
        lost.dropped = true;
        emit("drop " + event, std::move(lost));
      }
      Deliver(next, packet, event, emit);
    }
  }

 private:
  void Crash(State& next, int peer) const {
    next.restarted = true;
    if (peer < 2 && next.phase[peer] != Phase::kIdle) {
      next.phase[peer] = Phase::kStopped;
    }
    if (fault_ == Fault::kForgetVote) {
      next.disks[peer].accepted = 0;
      next.disks[peer].name = Name::kNone;
    }
  }

  // A power cut loses both sends, even when the new image survives.
  // The owner has spent its one turn.
  template <class Emit, class Persist, class Publish>
  void Save(State state, int owner, const std::string& event, Emit emit, Persist persist, Publish publish) const {
    state.phase[owner] = Phase::kStopped;
    if (!state.restarted) {
      auto before = state;
      Crash(before, owner);
      emit(event + ", restart before save", std::move(before));
    }
    persist(state);
    if (!state.restarted) {
      auto after = state;
      Crash(after, owner);
      emit(event + ", restart after save", std::move(after));
    }

    for (int peer : {0, 1, 2}) {
      if (peer != owner) {
        publish(state, peer);
      }
    }
    emit(event + ", broadcast", std::move(state));
  }

  static void Vote(State& next, int peer, int owner, Name name) {
    next.disks[peer] = {owner + 1, owner + 1, name};
    next.votes[owner][static_cast<int>(name)] |= 1u << peer;
  }

  template <class Emit>
  void Deliver(State state, Packet packet, const std::string& event, Emit emit) const {
    const auto [kind, owner, peer, name] = packet;
    const int ballot = owner + 1;
    const auto local = state.disks[owner];
    const auto voter = state.disks[peer];
    const bool active = local.promised == ballot;

    if (kind == Kind::kPromise) {
      if (state.phase[owner] != Phase::kPreparing || !active) {
        emit("ignore " + event, std::move(state));
        return;
      }

      // There is at most one earlier ballot. If either promise has a
      // vote it can only be A's vote for Steve.
      const Name fresh = owner == 0 ? Name::kSteve : Name::kShirley;
      const Name prior = local.accepted ? local.name : name;
      const Name selected = prior == Name::kNone ? fresh : prior;
      Save(
          state, owner, event, emit, [=](State& next) { Vote(next, owner, owner, selected); },
          [=](State& next, int other) {
            next.phase[owner] = Phase::kVoting;
            Send(next, {Kind::kAccept, owner, other, selected});
          });
      return;
    }

    if (kind == Kind::kAccepted) {
      if (state.phase[owner] == Phase::kVoting && active && local.name == name) {
        state.printed[owner] = name;
        state.phase[owner] = Phase::kStopped;
      }
      emit(event, std::move(state));
      return;
    }

    const bool prepare = kind == Kind::kPrepare;
    if (ballot < voter.promised || (prepare && ballot == voter.promised)) {
      emit("reject " + event, std::move(state));
      return;
    }

    const Packet reply{prepare ? Kind::kPromise : Kind::kAccepted, owner, peer, prepare ? voter.name : name};
    for (Cut cut : {Cut::kNone, Cut::kBefore, Cut::kAfter}) {
      if (cut != Cut::kNone && state.restarted) {
        continue;
      }
      auto next = state;
      if (cut != Cut::kBefore) {
        if (prepare) {
          next.disks[peer].promised = ballot;
        } else {
          Vote(next, peer, owner, name);
        }
      }
      if (cut == Cut::kNone || (!prepare && fault_ == Fault::kReplyFirst)) {
        Send(next, reply);
      }
      if (cut != Cut::kNone) {
        Crash(next, peer);
      }
      const auto suffix = cut == Cut::kNone     ? ""
                          : cut == Cut::kBefore ? ", restart before save"
                                                : ", restart after save";
      emit(event + suffix, std::move(next));
    }
  }

  Fault fault_;
};

void Run(Fault fault, const std::string& expected) {
  auto result = simulation::Explore(State{}, Model(fault), 1000000);
  result.Print("classic");
  assert(!result.cutoffs && result.failure == expected);
  assert(!expected.empty() || result.terminals > 0);
}

}  // namespace
}  // namespace quorumkit::paxos::test

int main() {
  using quorumkit::paxos::test::Fault;
  using quorumkit::paxos::test::Run;

  Run(Fault::kNone, "");
  Run(Fault::kForgetVote, "two names chosen");
  Run(Fault::kReplyFirst, "receipt before two saves");
}
