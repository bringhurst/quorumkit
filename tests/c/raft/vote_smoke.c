#include <assert.h>
#include <stddef.h>

#include "quorumkit/raft.h"

// A writes the joint list at 2 and the final list at 4. Only the last
// commit lets a new read use the final list alone.
static void check_configuration(void) {
  assert(quorumkit_raft_configuration_stable(0, 1, false));
  assert(!quorumkit_raft_configuration_stable(2, 1, true));
  assert(!quorumkit_raft_configuration_stable(2, 3, true));
  assert(!quorumkit_raft_configuration_stable(4, 3, false));
  assert(quorumkit_raft_configuration_stable(4, 4, false));

  assert(!quorumkit_raft_configuration_stable(UINT64_MAX, UINT64_MAX - 1, false));
  assert(quorumkit_raft_configuration_stable(UINT64_MAX, UINT64_MAX, false));
}

int main(void) {
  check_configuration();
  assert(quorumkit_initialize());
  assert(quorumkit_initialize());

  const quorumkit_raft_log_position local_log = {.term = 8, .index = 40};
  quorumkit_raft_replica* replica = quorumkit_raft_replica_create((quorumkit_raft_hard_state){.term = 9}, local_log);
  assert(replica != NULL);

  bool has_quorum = true;
  assert(!quorumkit_raft_has_leader_quorum(replica, NULL, 1, &has_quorum) && has_quorum);
  assert(quorumkit_raft_has_leader_quorum(replica, NULL, 0, &has_quorum) && !has_quorum);

  quorumkit_raft_vote_request request = {.term = 9, .candidate = 0, .last_log = local_log};
  quorumkit_raft_vote_result result = quorumkit_raft_request_vote(replica, request);
  assert(result.granted && result.hard_state.term == 9);
  assert(result.hard_state.has_vote && result.hard_state.voted_for == 0);
  assert(quorumkit_raft_request_vote(replica, request).granted);

  request.candidate = 2;
  result = quorumkit_raft_request_vote(replica, request);
  assert(!result.granted && result.hard_state.term == 9);
  assert(result.hard_state.has_vote && result.hard_state.voted_for == 0);

  request.term = 8;
  result = quorumkit_raft_request_vote(replica, request);
  assert(!result.granted && result.hard_state.term == 9);
  assert(result.hard_state.has_vote && result.hard_state.voted_for == 0);

  assert(quorumkit_raft_pre_vote(replica, 10, local_log));
  assert(!quorumkit_raft_pre_vote(replica, 8, local_log));
  assert(!quorumkit_raft_pre_vote(replica, 10, (quorumkit_raft_log_position){.term = 8, .index = 39}));

  request.term = 10;
  request.last_log.index = 39;
  result = quorumkit_raft_request_vote(replica, request);
  assert(!result.granted && result.hard_state.term == 10);
  assert(!result.hard_state.has_vote);

  request.last_log = (quorumkit_raft_log_position){.term = 7, .index = 41};
  result = quorumkit_raft_request_vote(replica, request);
  assert(!result.granted && !result.hard_state.has_vote);

  request.last_log = (quorumkit_raft_log_position){.term = 9, .index = 1};
  result = quorumkit_raft_request_vote(replica, request);
  assert(result.granted && result.hard_state.term == 10);
  assert(result.hard_state.has_vote && result.hard_state.voted_for == 2);

  quorumkit_raft_replica_destroy(replica);
  return 0;
}
