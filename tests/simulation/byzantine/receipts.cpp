#include <array>
#include <bit>
#include <cassert>
#include <compare>
#include <string>

#include "explore.hpp"

namespace {

// Alice wants Steve. Bob wants Shirley. Can each walk home with enough
// signatures for the same drawing? B can sign both receipts. Everyone
// else saves one choice before signing. Try losing one saved choice.
// See Lamport, Byzantizing Paxos by Refinement, section 3, pages 6-7.
constexpr int kB = 1;
constexpr std::array kNames{"Steve", "Shirley"};
constexpr std::array kApplicants{"Alice", "Bob"};

enum class Recovery { kDisk, kForget };

struct State {
  std::array<unsigned, 2> issued{};
  std::array<unsigned, 2> received{};
  unsigned saved = 0;
  bool restarted = false;

  auto operator<=>(const State&) const = default;
};

struct Drawing {
  int members;
  int needed;
  Recovery recovery;

  template <class Emit>
  void Expand(const State& state, Emit emit) const {
    for (int peer = 0; peer < members; ++peer) {
      const auto bit = 1u << peer;
      const std::string signer(1, 'A' + peer);

      // A restart before the first vote changes nothing. In the broken
      // run a blank disk lets a returning signer vote a second time.
      if (peer != kB && !state.restarted && (state.saved & bit)) {
        State next = state;
        next.restarted = true;
        if (recovery == Recovery::kForget) {
          next.saved &= ~bit;
        }
        emit("restart " + signer, next);
      }

      for (size_t name = 0; name < kNames.size(); ++name) {
        State next = state;
        if (!(state.issued[name] & bit)) {
          if (peer != kB && (state.saved & bit)) {
            continue;
          }

          if (peer != kB) {
            next.saved |= bit;
          }
          next.issued[name] |= bit;
          emit(signer + " signs " + kNames[name], next);
        } else if (!(state.received[name] & bit)) {
          // Anyone can relay a genuine statement, even after a restart.
          // Replays add no names. Delay any delivery by choosing another.
          next.received[name] |= bit;
          emit(std::string(kApplicants[name]) + " gets " + signer + " for " + kNames[name], next);
        }
      }
    }
  }

  std::string Check(const State& state) const {
    for (size_t name = 0; name < kNames.size(); ++name) {
      if (state.received[name] & ~state.issued[name]) {
        return "receipt includes a name that never signed";
      }
    }

    if (std::popcount(state.received[0]) >= needed && std::popcount(state.received[1]) >= needed) {
      return "two winners";
    }
    return {};
  }
};

void Check(const std::string& name, Drawing drawing, size_t steps) {
  const auto result = quorumkit::simulation::Explore(State{}, drawing, 100000);
  result.Print(name);
  assert(result.cutoffs == 0);
  if (steps == 0) {
    assert(result.failure.empty());
    assert(result.terminals > 0);
  } else {
    assert(result.failure == "two winners");
    assert(result.path.size() == steps);
  }
}

}  // namespace

int main() {
  Check("two of three", {3, 2, Recovery::kDisk}, 8);
  Check("three of four", {4, 3, Recovery::kDisk}, 0);
  Check("forgotten vote", {4, 3, Recovery::kForget}, 13);
}
