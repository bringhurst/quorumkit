#include <array>
#include <cassert>
#include <compare>
#include <cstddef>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>

#include "explore.hpp"

namespace quorumkit::paxos::test {
namespace {

// Does an empty order fill a hole? A and B have chosen the empty string
// in slot 2. A's proposal for Shirley in slot 1 is still on its way to B.
// Race that proposal against C's prepare. See Paxos Made Simple, section 3,
// and History.Delivery.print for the rule at each printer.
enum class Entry { kMissing, kShirley, kEmptyOrder, kNoOp };
using Log = std::array<Entry, 2>;
enum class Fault { kNone, kPrintEarly, kForgetFirst, kReplaceEmpty };

enum class Event {
  kShirley,
  kShirleyReply,
  kFirstAtB,
  kFirstAtC,
  kSecondAtB,
  kSecondAtC,
  kPrepare,
  kPromise,
  kAcceptOne,
  kAcceptTwo,
  kReplyOne,
  kReplyTwo,
  kOneAtA,
  kOneAtB,
  kTwoAtA,
  kTwoAtB,
};

struct Printer {
  Log heard{};
  Log applied{};
  auto operator<=>(const Printer&) const = default;
};

struct State {
  // A and C each vote once per slot. Only B can overwrite a vote.
  // Only one packet of each kind can be in flight at a time.
  Log disk_b{Entry::kMissing, Entry::kEmptyOrder};
  bool promised = false;
  Log report{};
  Log disk_c{};
  bool a_leads = true;
  std::set<Event> mail{Event::kShirley, Event::kSecondAtB, Event::kSecondAtC, Event::kPrepare};

  Printer a{{Entry::kMissing, Entry::kEmptyOrder}, {}};
  Printer b;
  Printer c;
  bool restarted = false;
  bool retried = false;

  // The observer remembers both majorities after overwrite and the
  // prefix B printed before it lost its place.
  Log ab{Entry::kMissing, Entry::kEmptyOrder};
  Log bc{};
  Log before_restart{};
  auto operator<=>(const State&) const = default;
};

class Model {
 public:
  explicit Model(Fault fault) : fault_(fault) {}

  std::string Check(const State& state) const {
    assert(state.mail.size() <= 8);
    Log chosen{};
    for (size_t i : {0, 1}) {
      const auto earlier = state.ab[i];
      const auto later = state.bc[i];
      if (earlier != Entry::kMissing && later != Entry::kMissing && earlier != later) {
        return "two choices in slot " + std::to_string(i + 1);
      }
      chosen[i] = earlier == Entry::kMissing ? later : earlier;
    }

    for (const auto& printed : {state.a.applied, state.b.applied, state.c.applied, state.before_restart}) {
      if (printed[0] == Entry::kMissing && printed[1] != Entry::kMissing) {
        return "printed slot 2 before slot 1";
      }
      for (size_t i : {0, 1}) {
        if (printed[i] != Entry::kMissing && printed[i] != chosen[i]) {
          return "printed an unchosen entry";
        }
      }
    }

    if (state.retried && state.mail.empty()) {
      if (chosen[0] == Entry::kMissing || chosen[1] != Entry::kEmptyOrder || state.a.applied != chosen ||
          state.b.applied != chosen || state.c.applied != chosen) {
        return "incomplete log after repair";
      }
    }
    return {};
  }

  void Expand(const State& state, auto emit) const {
    if (!state.restarted) {
      auto next = state;
      next.restarted = true;
      next.before_restart = next.b.applied;
      next.b = {};
      if (fault_ == Fault::kForgetFirst) {
        next.disk_b[0] = Entry::kMissing;
      }
      emit("restart B", std::move(next));
    }

    for (auto event : state.mail) {
      auto next = state;
      next.mail.erase(event);
      const auto action = Deliver(next, event);
      emit(action, std::move(next));
    }

    // Drop every delivery acknowledgment. Once the network drains,
    // C can send both decisions to the restarted learner one more time.
    if (state.mail.empty() && state.restarted && !state.retried) {
      auto next = state;
      next.retried = true;
      next.mail = {Event::kOneAtB, Event::kTwoAtB};
      emit("C retries both decisions at B", std::move(next));
    }
  }

 private:
  void Hear(Printer& printer, size_t slot, Entry entry) const {
    printer.heard[slot] = entry;
    for (size_t i : {0, 1}) {
      if (printer.heard[i] == Entry::kMissing && fault_ != Fault::kPrintEarly) {
        break;
      }
      printer.applied[i] = printer.heard[i];
    }
  }

  std::string Deliver(State& next, Event event) const {
    using enum Event;
    switch (event) {
      case kShirley:
        if (next.promised) {
          return "B rejects Shirley at ballot 1";
        }
        next.disk_b[0] = Entry::kShirley;
        next.ab[0] = Entry::kShirley;
        next.mail.insert(kShirleyReply);
        return "B saves Shirley at ballot 1";

      case kShirleyReply:
        if (next.a_leads) {
          Hear(next.a, 0, Entry::kShirley);
          next.mail.insert({kFirstAtB, kFirstAtC});
        }
        return "A gets B's vote for Shirley";

      case kFirstAtB:
      case kFirstAtC:
        Hear(event == kFirstAtB ? next.b : next.c, 0, Entry::kShirley);
        return event == kFirstAtB ? "B learns Shirley from A" : "C learns Shirley from A";

      case kSecondAtB:
      case kSecondAtC:
        Hear(event == kSecondAtB ? next.b : next.c, 1, Entry::kEmptyOrder);
        return event == kSecondAtB ? "B learns slot 2 from A" : "C learns slot 2 from A";

      case kPrepare:
        next.promised = true;
        next.report = next.disk_b;
        next.mail.insert(kPromise);
        return "B promises ballot 3";

      case kPromise:
        // C's own promise has no votes. B's report covers both slots.
        next.disk_c = next.report;
        if (next.disk_c[0] == Entry::kMissing) {
          next.disk_c[0] = Entry::kNoOp;
        }
        if (fault_ == Fault::kReplaceEmpty) {
          next.disk_c[1] = Entry::kNoOp;
        }
        next.mail.insert({kAcceptOne, kAcceptTwo});
        return "C saves both slots from B's report";

      case kAcceptOne:
      case kAcceptTwo: {
        const size_t slot = event == kAcceptOne ? 0 : 1;
        next.disk_b[slot] = next.disk_c[slot];
        next.bc[slot] = next.disk_b[slot];
        next.mail.insert(slot == 0 ? kReplyOne : kReplyTwo);
        return "B saves slot " + std::to_string(slot + 1) + " at ballot 3";
      }

      case kReplyOne:
      case kReplyTwo: {
        const size_t slot = event == kReplyOne ? 0 : 1;
        Hear(next.c, slot, next.disk_c[slot]);
        next.mail.insert(slot == 0 ? kOneAtA : kTwoAtA);
        next.mail.insert(slot == 0 ? kOneAtB : kTwoAtB);
        return "C gets B's vote for slot " + std::to_string(slot + 1);
      }

      case kOneAtA:
      case kTwoAtA: {
        const size_t slot = event == kOneAtA ? 0 : 1;
        next.a_leads = false;
        Hear(next.a, slot, next.disk_c[slot]);
        return "A learns slot " + std::to_string(slot + 1) + " from C";
      }

      case kOneAtB:
      case kTwoAtB: {
        const size_t slot = event == kOneAtB ? 0 : 1;
        Hear(next.b, slot, next.disk_c[slot]);
        return "B learns slot " + std::to_string(slot + 1) + " from C";
      }
    }
    throw std::logic_error("Unknown delivery");
  }

  Fault fault_;
};

void Run(Fault fault, const std::string& expected) {
  const auto result = simulation::Explore(State{}, Model(fault), 100000);
  result.Print("two slots");
  assert(result.cutoffs == 0 && result.failure == expected);
  assert(!expected.empty() || result.terminals > 0);
}

}  // namespace
}  // namespace quorumkit::paxos::test

int main() {
  using quorumkit::paxos::test::Fault;
  using quorumkit::paxos::test::Run;

  Run(Fault::kNone, "");
  Run(Fault::kPrintEarly, "printed slot 2 before slot 1");
  Run(Fault::kForgetFirst, "two choices in slot 1");
  Run(Fault::kReplaceEmpty, "two choices in slot 2");
}
