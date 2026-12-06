#include <cassert>
#include <limits>
#include <memory>

#include "quorumkit.h"

int main() {
  assert(quorumkit_initialize());

  constexpr auto term = std::numeric_limits<uint64_t>::max();
  constexpr auto candidate = std::numeric_limits<uint64_t>::max();
  constexpr quorumkit_log_position last_log{.term = 7, .index = 42};
  constexpr quorumkit_hard_state recovered{.term = term, .voted_for = candidate, .has_vote = true};

  std::unique_ptr<quorumkit_replica, decltype(&quorumkit_replica_destroy)> replica{
      quorumkit_replica_create(recovered, last_log), quorumkit_replica_destroy};
  assert(replica);

  auto result = quorumkit_request_vote(replica.get(), {.term = term, .candidate = 1, .last_log = last_log});
  assert(!result.granted && result.hard_state.term == term);
  assert(result.hard_state.has_vote && result.hard_state.voted_for == candidate);

  result = quorumkit_request_vote(replica.get(), {.term = term, .candidate = candidate, .last_log = last_log});
  assert(result.granted);
  return 0;
}
