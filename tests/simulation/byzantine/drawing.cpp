#include <array>
#include <bit>
#include <cassert>
#include <compare>
#include <string>

#include "explore.hpp"

namespace {

// A and C approve Steve. B signs anything. Can a coordinator get three
// votes for Shirley before D hears about Steve? Let a second prepare
// interrupt any save. See Byzantizing Paxos by Refinement, sections 5-6.
using Signers = unsigned;
constexpr Signers kB = 2;
constexpr std::array<Signers, 3> kHonest{1, 4, 8};
constexpr std::array<Signers, 4> kTriples{7, 11, 13, 14};
constexpr std::array kNames{"Steve", "Shirley"};

std::string Names(Signers set) {
  std::string names;
  for (unsigned i = 0; i < 4; ++i) {
    if (set & (1u << i)) {
      names += 'A' + i;
    }
  }
  return names;
}

struct Ballot {
  std::array<Signers, 2> approved{};
  std::array<Signers, 2> voted{};

  Signers Active() const { return approved[0] | approved[1] | voted[0] | voted[1]; }
  auto operator<=>(const Ballot&) const = default;
};

struct State {
  std::array<Ballot, 2> ballot{};
  Signers promised = 0;  // Honest replies to the second prepare.
  Signers late = 0;      // One vote after a promise in a broken run.
  unsigned receipts = 0;

  auto operator<=>(const State&) const = default;
};

enum class Fault { kNone, kRepeatB, kForgetPromise };

// The second coordinator can carry any subset of the signed pages. Each
// recipient can hear a different story from B. Keep one proof for each
// enabled name. The proof itself never enters a voter's next report.
std::string Permission(const State& state, unsigned name, Fault fault) {
  const auto& first = state.ballot[0];
  const Signers voters = (first.voted[0] | first.voted[1]) & ~state.late;
  const Signers against = first.voted[1 - name] & ~state.late;

  for (Signers pages = 0; pages < 16; ++pages) {
    if (pages & ~(state.promised | kB)) {
      continue;
    }

    const int extra = fault == Fault::kRepeatB && (pages & kB) ? 1 : 0;
    const Signers honest = pages & ~kB;
    const auto blank = honest & ~voters;
    const auto fits = honest & ~against;
    const auto witnesses = honest & first.approved[name];

    // For each test, give B the most helpful statement it could sign.
    // A blank vote and approval of this name help all three tests at once.
    const int copies = std::popcount(pages & kB) + extra;
    if (std::popcount(blank) + copies >= 3) {
      return "blank " + Names(blank | (pages & kB)) + (extra ? "+B" : "");
    }
    if (std::popcount(fits) + copies >= 3 && std::popcount(witnesses) + copies >= 2) {
      return "votes " + Names(fits | (pages & kB)) + (extra ? "+B" : "") + ", witnesses " +
             Names(witnesses | (pages & kB));
    }
  }
  return {};
}

// Check the shortcut above against every story B can tell. B can claim
// no vote or either vote, and any subset of the two approvals. Count
// qualifying reports one at a time, including witnesses outside the
// three used to check the votes. Omitting a page cannot raise a count.
struct Page {
  int vote = -1;
  unsigned approvals = 0;
};

bool Allows(const std::array<Page, 4>& reports, Signers present, int name) {
  int blank = 0;
  int fits = 0;
  int witnesses = 0;
  for (unsigned i = 0; i < reports.size(); ++i) {
    if (!(present & (1u << i))) {
      continue;
    }

    const auto& page = reports[i];
    blank += page.vote == -1;
    fits += page.vote == -1 || page.vote == name;
    witnesses += (page.approvals >> name) & 1u;
  }
  return blank >= 3 || (fits >= 3 && witnesses >= 2);
}

void CheckReports() {
  // Nine possible combinations of vote and approval at A, C and D.
  for (int pattern = 0; pattern < 9 * 9 * 9; ++pattern) {
    State state;
    std::array<Page, 4> pages;
    int rest = pattern;
    for (unsigned i : {0u, 2u, 3u}) {
      const int vote = rest % 3 - 1;
      const int approval = (rest / 3) % 3 - 1;
      rest /= 9;

      if (vote >= 0) {
        pages[i].vote = vote;
        state.ballot[0].voted[vote] |= 1u << i;
      }
      if (approval >= 0) {
        pages[i].approvals = 1u << approval;
        state.ballot[0].approved[approval] |= 1u << i;
      }
    }

    for (Signers replies = 0; replies < 16; ++replies) {
      if (replies & kB) {
        continue;
      }
      state.promised = replies;
      for (int name : {0, 1}) {
        bool possible = Allows(pages, replies, name);
        for (int vote : {-1, 0, 1}) {
          for (unsigned approvals = 0; approvals < 4; ++approvals) {
            pages[1] = {vote, approvals};
            possible |= Allows(pages, replies | kB, name);
          }
        }
        assert(possible == !Permission(state, name, Fault::kNone).empty());
      }
    }
  }
}

// A signed triple can reach anyone, even after the sender has moved
// on to another ballot. B can sign either name or sit out the relay.
template <class Deliver>
void Relay(Signers issued, Deliver deliver) {
  for (auto triple : kTriples) {
    if ((triple & (issued | kB)) == triple) {
      deliver(triple);
    }
  }
}

class Drawing {
 public:
  explicit Drawing(Fault fault) : fault_(fault) {}

  std::string Check(const State& state) const {
    // Count real saves independently of the relay and permission tests.
    // B alone cannot turn one honest approval or vote into a quorum.
    unsigned possible = 0;
    for (const auto& ballot : state.ballot) {
      for (unsigned name : {0u, 1u}) {
        if (ballot.voted[name] && std::popcount(ballot.approved[name]) < 2) {
          return "vote without two honest approvals";
        }
        if (std::popcount(ballot.voted[name]) >= 2) {
          possible |= 1u << name;
        }
      }
    }

    // In a broken run, continue until both applicants actually get a
    // receipt. In the good run check even the votes nobody delivered.
    if (fault_ == Fault::kNone && possible == 3) {
      return "two sets of votes can settle the drawing";
    }
    if (state.receipts & ~possible) {
      return "receipt without two honest votes";
    }
    if (state.receipts == 3) {
      return "two applicants learned different winners";
    }
    return {};
  }

  template <class Emit>
  void Expand(const State& state, Emit emit) const {
    const auto raised = state.promised | state.ballot[1].Active();
    for (auto peer : kHonest) {
      if (!(raised & peer)) {
        auto next = state;
        next.promised |= peer;
        emit(Names(peer) + " promises ballot 2 and signs its report", next);
      }
    }

    for (unsigned round : {0u, 1u}) {
      const auto& ballot = state.ballot[round];
      for (unsigned name : {0u, 1u}) {
        const auto choice = std::string(kNames[name]) + " at " + std::to_string(round + 1);
        const std::string proof = round == 0 ? "blank ACD" : Permission(state, name, fault_);
        for (auto peer : kHonest) {
          const bool closed = round == 0 && (raised & peer);
          if (!closed && !proof.empty() && !((ballot.approved[0] | ballot.approved[1]) & peer)) {
            auto next = state;
            next.ballot[round].approved[name] |= peer;
            emit(Names(peer) + " approves " + choice + " on " + proof, next);
          }

          // Lose one promise before a vote. The earlier signed page
          // still reports the votes at promise time.
          const bool forget = fault_ == Fault::kForgetPromise && !state.late && (state.promised & peer) &&
                              !(state.ballot[1].Active() & peer);
          if ((closed && !forget) || ((ballot.voted[0] | ballot.voted[1]) & peer)) {
            continue;
          }
          Relay(ballot.approved[name], [&](Signers from) {
            auto next = state;
            if (closed) {
              next.late = peer;
            }
            next.ballot[round].voted[name] |= peer;
            emit(Names(peer) + (closed ? " forgets its promise and votes " : " votes ") + choice + " on " + Names(from),
                 next);
          });
        }

        if (!(state.receipts & (1u << name))) {
          Relay(ballot.voted[name], [&](Signers from) {
            auto next = state;
            next.receipts |= 1u << name;
            emit(std::string(name == 0 ? "Alice" : "Bob") + " learns " + choice + " from " + Names(from), next);
          });
        }
      }
    }
  }

 private:
  Fault fault_;
};

}  // namespace

int main() {
  using quorumkit::simulation::Explore;
  CheckReports();
  const auto good = Explore(State{}, Drawing(Fault::kNone), 200000);
  good.Print("drawing");
  assert(good.cutoffs == 0 && good.failure.empty());
  assert(good.states == 55972 && good.transitions == 213280 && good.depth == 16 && good.terminals == 1844);

  const auto repeated = Explore(State{}, Drawing(Fault::kRepeatB), 200000);
  repeated.Print("repeat B");
  assert(repeated.cutoffs == 0 && repeated.path.size() == 11);
  assert(repeated.failure == "two applicants learned different winners");

  const auto lost = Explore(State{}, Drawing(Fault::kForgetPromise), 200000);
  lost.Print("lost promise");
  assert(lost.cutoffs == 0 && lost.path.size() == 12);
  assert(lost.failure == "two applicants learned different winners");
}
