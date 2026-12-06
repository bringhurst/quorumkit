#include <cassert>
#include <limits>

#include "quorumkit/replica.hpp"

int main() {
  constexpr auto term = std::numeric_limits<uint64_t>::max();
  constexpr auto candidate = std::numeric_limits<uint64_t>::max();
  constexpr quorumkit::LogPosition last_log{.term = 7, .index = 42};
  constexpr quorumkit::HardState recovered{.term = term, .voted_for = candidate, .has_vote = true};

  auto replica = quorumkit::Replica::Create(recovered, last_log);
  assert(replica);

  auto result = replica->RequestVote({.term = term, .candidate = 1, .last_log = last_log});
  assert(!result.granted && result.hard_state.term == term);
  assert(result.hard_state.has_vote && result.hard_state.voted_for == candidate);

  result = replica->RequestVote({.term = term, .candidate = candidate, .last_log = last_log});
  assert(result.granted);
  return 0;
}
