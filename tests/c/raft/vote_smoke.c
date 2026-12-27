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

// A and B elected A using the voters in a snapshot at 4. A learns
// that its first entry committed. Try plans from before and after it.
static void check_change(void) {
  const uint64_t voters[] = {1, 2, 3};
  const uint64_t reversed[] = {3, 2, 1};
  const uint64_t duplicate[] = {1, 2, 2};
  const quorumkit_raft_configuration group = {.voters = voters, .count = 3};
  quorumkit_raft_change_guard guard = {.term = 8, .configuration_index = 4, .voters = reversed, .count = 3};

  quorumkit_raft_replica* replica = quorumkit_raft_replica_create((quorumkit_raft_hard_state){.term = 7},
                                                                  (quorumkit_raft_log_position){.term = 7, .index = 4});
  assert(replica != NULL);
  assert(quorumkit_raft_check_change(replica, 4, 4, false, guard) == QUORUMKIT_RAFT_CHANGE_REJECTED);
  assert(quorumkit_raft_begin_campaign(replica, group, 1, UINT64_MAX));
  assert(quorumkit_raft_check_change(replica, 4, 4, false, guard) == QUORUMKIT_RAFT_CHANGE_REJECTED);

  const quorumkit_raft_vote_reply vote = {.peer = 2, .request_term = 8, .term = 8, .granted = true};
  assert(quorumkit_raft_receive_vote_reply(replica, vote).role == QUORUMKIT_RAFT_LEADER);

  quorumkit_raft_log_position entry;
  assert(quorumkit_raft_append_local(replica, UINT64_MAX, &entry) && entry.index == 5);
  assert(quorumkit_raft_check_change(replica, 4, 4, false, guard) == QUORUMKIT_RAFT_CHANGE_BUSY);
  assert(quorumkit_raft_check_change(replica, 5, 4, true, guard) == QUORUMKIT_RAFT_CHANGE_BUSY);
  assert(quorumkit_raft_check_change(replica, 5, 4, false, guard) == QUORUMKIT_RAFT_CHANGE_READY);

  assert(quorumkit_raft_check_change(NULL, 5, 4, false, guard) == QUORUMKIT_RAFT_CHANGE_REJECTED);
  assert(quorumkit_raft_check_change(replica, 5, 5, false, guard) == QUORUMKIT_RAFT_CHANGE_REJECTED);

  guard.term = 7;
  assert(quorumkit_raft_check_change(replica, 5, 4, false, guard) == QUORUMKIT_RAFT_CHANGE_REJECTED);

  guard.term = 8;
  guard.voters = duplicate;
  assert(quorumkit_raft_check_change(replica, 5, 4, false, guard) == QUORUMKIT_RAFT_CHANGE_REJECTED);
  guard.voters = NULL;
  assert(quorumkit_raft_check_change(replica, 5, 4, false, guard) == QUORUMKIT_RAFT_CHANGE_REJECTED);
  guard.voters = voters;
  guard.count = SIZE_MAX;
  assert(quorumkit_raft_check_change(replica, 5, 4, false, guard) == QUORUMKIT_RAFT_CHANGE_REJECTED);
  guard.count = 0;
  assert(quorumkit_raft_check_change(replica, 5, 4, false, guard) == QUORUMKIT_RAFT_CHANGE_REJECTED);

  guard.count = 3;
  guard.configuration_index = UINT64_MAX;
  assert(quorumkit_raft_check_change(replica, 5, UINT64_MAX, false, guard) == QUORUMKIT_RAFT_CHANGE_REJECTED);

  // Even a committed joint list needs its final entry before another change.
  assert(quorumkit_raft_append_membership(replica, 5, UINT64_MAX, voters, 2, &entry) && entry.index == 6);
  guard.configuration_index = 6;
  guard.count = 2;
  assert(quorumkit_raft_check_change(replica, 6, 6, false, guard) == QUORUMKIT_RAFT_CHANGE_BUSY);

  assert(quorumkit_raft_append_membership(replica, 6, UINT64_MAX, NULL, 0, &entry) && entry.index == 7);
  assert(quorumkit_raft_check_change(replica, 7, 6, false, guard) == QUORUMKIT_RAFT_CHANGE_REJECTED);
  guard.configuration_index = 7;
  assert(quorumkit_raft_check_change(replica, 6, 7, false, guard) == QUORUMKIT_RAFT_CHANGE_BUSY);
  assert(quorumkit_raft_check_change(replica, 7, 7, false, guard) == QUORUMKIT_RAFT_CHANGE_READY);

  quorumkit_raft_replica_destroy(replica);
}

int main(void) {
  check_configuration();
  check_change();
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
