// Where can the Registry commit when each office has a different prefix?
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <vector>

#include "quorumkit/raft/replica.hpp"

namespace quorumkit::raft {
namespace {

constexpr HardState kBeforeElection{.term = 2, .voted_for = 0, .has_vote = false};

// The front desk (1) needs the south office (3) on the new list. During
// the move it also needs the north office (2) on the old list. The two
// other voters are offline. No vote or match comes from either one.
void Elect(Replica& replica, uint64_t term, bool joint) {
  const std::array<uint64_t, 3> old{1, 2, 5};
  const std::array<uint64_t, 3> voters{1, 3, 4};
  ConfigurationView group{.voters = voters};
  if (joint) {
    group.old_voters = old;
  }

  assert(replica.BeginCampaign(group, 1, term));
  if (joint) {
    const auto reply = replica.ReceiveVoteReply({.peer = 2, .request_term = term, .term = term, .granted = true});
    assert(reply.role == QUORUMKIT_RAFT_CANDIDATE);
  }

  const auto reply = replica.ReceiveVoteReply({.peer = 3, .request_term = term, .term = term, .granted = true});
  assert(reply.role == QUORUMKIT_RAFT_LEADER);
}

// Try every cut between terms and every pair of matching prefixes. Work
// in counts so the reference can cover the last possible log position.
void CheckWindow(uint64_t base, bool joint) {
  constexpr uint64_t count = 9;
  const LogPosition committed{.term = 1, .index = base};
  const uint64_t tip = base + count;

  for (uint64_t older = 0; older <= count; ++older) {
    auto leader = Replica::Create(kBeforeElection, {.term = older == 0 ? 1u : 2u, .index = base + older}).value();
    Elect(leader, 3, joint);

    std::vector<uint64_t> terms(older, 2);
    for (uint64_t i = older; i < count; ++i) {
      assert(leader.AppendLocal(tip));
      terms.push_back(3);
    }

    for (uint64_t north = 0; north <= count; ++north) {
      for (uint64_t south = 0; south <= count; ++south) {
        const Match matches[] = {{3, base + south}, {1, tip}, {2, base + north}};
        const uint64_t saved = joint ? std::min(north, south) : south;
        const uint64_t expected = saved > older ? base + saved : base;
        assert(leader.LeaderCommit(committed, terms, matches) == expected);
      }
    }

    // A caller that has applied the whole suffix has no new candidates.
    assert(leader.LeaderCommit({.term = terms.back(), .index = tip}, {}, {}) == tip);
  }
}

void ReplaceSuffix() {
  auto replica = Replica::Create(kBeforeElection, {.term = 2, .index = 8}).value();
  Elect(replica, 3, false);
  assert(replica.AppendLocal(9));
  assert(replica.AppendLocal(10));

  constexpr LogPosition base{.term = 1, .index = 7};
  const uint64_t first[] = {2, 3, 3};
  const Match saved[] = {{1, 10}, {3, 9}};
  assert(replica.LeaderCommit(base, first, saved) == 9);

  // The query above is hypothetical. Only index 7 has committed. A new
  // leader replaces both term-3 entries with a single entry from term 4.
  const uint64_t replacement[] = {4};
  const auto changed = replica.AppendEntries({.base = base, .terms = first, .committed = 7},
                                             {.term = 4, .previous = {2, 8}, .terms = replacement, .leader_commit = 7});
  assert(changed && changed->accepted && changed->last_log.index == 9);
  Elect(replica, 5, false);
  assert(replica.AppendLocal(10));

  // The log has the same length again. Index 9 is now an older entry.
  const uint64_t next[] = {2, 4, 5};
  const Match caught_up[] = {{1, 10}, {3, 10}};
  assert(replica.LeaderCommit(base, next, saved) == 7);
  assert(replica.LeaderCommit(base, next, caught_up) == 10);

  // Counting old terms is valid only after checking every term and the
  // tip. A stale or unordered view cannot establish a commit.
  const uint64_t backwards[] = {5, 4, 5};
  const uint64_t future[] = {2, 4, 6};
  const uint64_t short_window[] = {4, 5};
  assert(!replica.LeaderCommit(base, first, caught_up));
  assert(!replica.LeaderCommit(base, backwards, caught_up));
  assert(!replica.LeaderCommit(base, future, caught_up));
  assert(!replica.LeaderCommit(base, short_window, caught_up));
}

}  // namespace
}  // namespace quorumkit::raft

int main() {
  for (bool joint : {false, true}) {
    quorumkit::raft::CheckWindow(7, joint);
    quorumkit::raft::CheckWindow(UINT64_MAX - 9, joint);
  }

  quorumkit::raft::ReplaceSuffix();
}
