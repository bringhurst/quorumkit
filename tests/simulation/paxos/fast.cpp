#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <compare>
#include <cstdint>
#include <stdexcept>
#include <string>

#include "explore.hpp"

namespace quorumkit::paxos::test {
namespace {

// A says Steve. B says Shirley. C never voted. D and E stay silent.
// Could the missing replies hide a decision? Try every way to finish the
// drawing. See Fast Paxos, figure 2, and Fast Flexible Paxos, eq. 12.
enum class Name : uint8_t { kNone, kSteve, kShirley };
constexpr std::array kCaptions{Name::kSteve, Name::kShirley};
using Votes = std::array<Name, 5>;

enum class Fault { kNone, kThreeVotes, kIgnoreMissing };

std::string Text(Name name) {
  switch (name) {
    case Name::kNone:
      return "no vote";
    case Name::kSteve:
      return "Steve";
    case Name::kShirley:
      return "Shirley";
  }
  throw std::logic_error("Unknown name");
}

// The coordinator sees three answers. A report of no vote rules out
// that voter. Give both missing voters to each applicant in turn.
using Reports = std::array<Name, 3>;

Name Recover(const Reports& reports, Name fresh, Fault fault) {
  const int needed = fault == Fault::kThreeVotes ? 3 : 4;
  const int missing = fault == Fault::kIgnoreMissing ? 0 : 2;
  const auto steve = std::count(reports.begin(), reports.end(), Name::kSteve);
  const auto shirley = std::count(reports.begin(), reports.end(), Name::kShirley);

  if (steve && (!shirley || steve + missing >= needed)) {
    return Name::kSteve;
  }
  if (shirley && (!steve || shirley + missing >= needed)) {
    return Name::kShirley;
  }
  return fresh;
}

// Look behind the two missing replies. Which winners can the coordinator
// rule out from ABC alone? Enumerate the nine possible pairs of disks.
bool CouldWin(Reports abc, Name name, int needed) {
  constexpr std::array choices{Name::kNone, Name::kSteve, Name::kShirley};
  for (auto d : choices) {
    for (auto e : choices) {
      const Votes votes{abc[0], abc[1], abc[2], d, e};
      if (std::count(votes.begin(), votes.end(), name) >= needed) {
        return true;
      }
    }
  }
  return false;
}

void Split() {
  constexpr auto alice = Name::kSteve;
  constexpr auto bob = Name::kShirley;
  const Reports split{alice, bob, Name::kNone};
  const Reports withC{alice, bob, alice};

  for (auto name : kCaptions) {
    assert(CouldWin(split, name, 3));
    assert(!CouldWin(split, name, 4));
    assert(Recover(split, name, Fault::kNone) == name);

    assert(CouldWin(withC, name, 4) == (name == alice));
    assert(Recover(withC, name, Fault::kNone) == alice);
  }
}

struct State {
  // The observer remembers each fast save after a classic vote has
  // replaced it on disk. Every fast acknowledgment goes missing.
  Votes fast{};
  unsigned promised = 0;
  Name proposal = Name::kNone;
  unsigned classic = 0;

  auto operator<=>(const State&) const = default;
};

class Model {
 public:
  explicit Model(Fault fault) : fault_(fault) {}

  std::string Check(const State& state) const {
    // Check actual durable choices in both rounds. Never ask Recover
    // whether it picked a safe value or who might have voted for it.
    if (std::popcount(state.classic) == 3) {
      const int threshold = fault_ == Fault::kThreeVotes ? 3 : 4;
      for (auto name : kCaptions) {
        if (std::count(state.fast.begin(), state.fast.end(), name) >= threshold && name != state.proposal) {
          return "fast chose " + Text(name) + ", classic chose " + Text(state.proposal);
        }
      }
    }
    return {};
  }

  template <class Emit>
  void Expand(const State& state, Emit emit) const {
    if (std::popcount(state.classic) == 3) {
      return;
    }

    // A promise closes the fast round at one voter. Either missing
    // voter can still take a direct proposal until it votes in round two.
    const bool ready = std::popcount(state.promised) == 3;
    for (size_t i = 0; i < state.fast.size(); ++i) {
      const auto door = std::string(1, 'A' + i);
      const unsigned bit = 1u << i;
      if (!((state.promised | state.classic) & bit) && state.fast[i] == Name::kNone) {
        for (auto name : kCaptions) {
          auto next = state;
          next.fast[i] = name;
          emit(door + " saves " + Text(name), next);
        }
      }

      if (!ready && !(state.promised & bit)) {
        auto next = state;
        next.promised |= bit;
        emit(door + " promises and reports " + Text(state.fast[i]), next);
      }

      if (state.proposal != Name::kNone && !(state.classic & bit)) {
        auto next = state;
        next.classic |= bit;
        emit(door + " saves the classic proposal", next);
      }
    }

    if (ready && state.proposal == Name::kNone) {
      Reports reports{};
      size_t heard = 0;
      for (size_t i = 0; i < state.fast.size(); ++i) {
        if (state.promised & (1u << i)) {
          reports.at(heard++) = state.fast[i];
        }
      }
      assert(heard == reports.size());

      for (auto name : kCaptions) {
        auto next = state;
        next.proposal = Recover(reports, name, fault_);

        // In the two faulty runs, keep going to show two actual choices.
        if (fault_ == Fault::kNone) {
          for (auto winner : kCaptions) {
            assert(!CouldWin(reports, winner, 4) || next.proposal == winner);
          }
        }
        emit("recover with " + Text(name) + ", propose " + Text(next.proposal), next);
      }
    }
  }

 private:
  Fault fault_;
};

}  // namespace
}  // namespace quorumkit::paxos::test

int main() {
  using quorumkit::paxos::test::Fault;
  using quorumkit::paxos::test::Model;
  using quorumkit::paxos::test::State;
  using quorumkit::simulation::Explore;

  quorumkit::paxos::test::Split();

  const auto good = Explore(State{}, Model(Fault::kNone), 200000);
  good.Print("four fast votes");
  assert(good.cutoffs == 0 && good.failure.empty());
  assert(good.states == 85878 && good.transitions == 243555 && good.depth == 12 && good.terminals == 30600);

  const auto weak = Explore(State{}, Model(Fault::kThreeVotes), 200000);
  weak.Print("three fast votes");
  assert(weak.cutoffs == 0 && weak.path.size() == 11);
  assert(weak.failure == "fast chose Shirley, classic chose Steve");

  const auto blind = Explore(State{}, Model(Fault::kIgnoreMissing), 200000);
  blind.Print("ignore missing votes");
  assert(blind.cutoffs == 0 && blind.path.size() == 12);
  assert(blind.failure == "fast chose Steve, classic chose Shirley");
}
