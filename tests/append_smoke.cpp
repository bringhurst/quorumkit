#include <array>
#include <cassert>
#include <limits>

#include "quorumkit/raft/replica.hpp"

int main() {
  constexpr std::array<uint64_t, 3> local{2, 3, 4};
  constexpr std::array<uint64_t, 2> incoming{2, 5};
  constexpr quorumkit::raft::LogPosition last{.term = 4, .index = 7};
  auto replica = quorumkit::raft::Replica::Create({.term = 4, .voted_for = 11, .has_vote = true}, last);
  assert(replica);

  quorumkit::raft::LogView log{.base = {.term = 2, .index = 4}, .terms = local, .committed = 5};
  quorumkit::raft::AppendRequest request{
      .term = 3, .previous = {.term = 2, .index = 4}, .terms = {}, .leader_commit = 9};
  const auto same_status = [](quorumkit::raft::Status a, quorumkit::raft::Status b) {
    return a.hard_state.term == b.hard_state.term && a.hard_state.has_vote == b.hard_state.has_vote &&
           a.hard_state.voted_for == b.hard_state.voted_for && a.last_log.term == b.last_log.term &&
           a.last_log.index == b.last_log.index && a.role == b.role && a.pre_vote_term == b.pre_vote_term &&
           a.pre_vote_round == b.pre_vote_round;
  };

  const auto append = [&] {
    const auto before = replica->GetStatus();
    quorumkit::raft::AppendResult plan{};
    const auto prepared = replica->PrepareAppend(log, request, plan);
    assert(same_status(before, replica->GetStatus()));

    const auto result = replica->AppendEntries(log, request);
    assert(bool(prepared) == bool(result));
    if (prepared && result) {
      assert(same_status(prepared->GetStatus(), replica->GetStatus()));
      assert(plan.accepted == result->accepted && plan.keep == result->keep && plan.skip == result->skip &&
             plan.committed == result->committed);
    }

    return result;
  };

  auto result = append();
  assert(result && !result->accepted && result->hard_state.term == 4 && result->hard_state.has_vote);

  request.term = 5;
  request.previous.term = 1;
  result = append();
  assert(result && !result->accepted && result->hard_state.term == 5 && !result->hard_state.has_vote);

  request.previous.term = 2;
  result = append();
  assert(result && result->accepted && result->keep == 3 && result->skip == 0 && result->committed == 5);

  request.terms = incoming;
  log.committed = 6;
  result = append();
  assert(result && !result->accepted && result->last_log.index == 7 && result->last_log.term == 4);

  log.committed = 5;
  result = append();
  assert(result && result->accepted && result->keep == 1 && result->skip == 1 && result->committed == 6);
  assert(result->last_log.index == 6 && result->last_log.term == 5);
  assert(!append());

  log.terms = incoming;
  log.committed = 6;
  result = append();
  assert(result && result->accepted && result->keep == 2 && result->skip == 2 && result->committed == 6);

  request.previous.index = std::numeric_limits<uint64_t>::max();
  assert(!append());

  const auto vote = replica->RequestVote({.term = 6, .candidate = 12, .last_log = last});
  assert(!vote.granted && vote.hard_state.term == 6 && !vote.hard_state.has_vote);
}
