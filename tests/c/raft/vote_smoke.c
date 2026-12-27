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

// Try every outage among four peers, including the peer numbered zero.
static size_t peers(unsigned mask, uint64_t* ids) {
  size_t count = 0;
  for (unsigned i = 0; i < 4; ++i) {
    if (mask & (1u << i)) {
      ids[count++] = i;
    }
  }

  return count;
}

static bool majority(unsigned voters, unsigned available) {
  uint64_t ids[4];
  size_t yes = peers(voters & available, ids);
  size_t no = peers(voters & ~available, ids);
  return yes > no;
}

// Remove each set of up to `losses` peers and check who can still vote.
static bool survives(unsigned voters, unsigned old, unsigned available, size_t losses) {
  for (unsigned down = 0; down < 16; ++down) {
    uint64_t ids[4];
    if (peers(down, ids) > losses) {
      continue;
    }

    unsigned left = available & ~down;
    if (!majority(voters, left) || (old && !majority(old, left))) {
      return false;
    }
  }

  return true;
}

static void check_margin(void) {
  uint64_t voters[4], old[4], available[4];
  quorumkit_raft_configuration group = {.voters = voters, .old_voters = old};
  for (unsigned current = 1; current < 16; ++current) {
    group.count = peers(current, voters);
    for (unsigned prior = 0; prior < 16; ++prior) {
      group.old_count = peers(prior, old);
      for (unsigned up = 0; up < 16; ++up) {
        size_t count = peers(up, available);
        for (size_t losses = 0; losses <= 4; ++losses) {
          assert(quorumkit_raft_can_lose(group, available, count, losses) == survives(current, prior, up, losses));
        }
      }
    }
  }

  const uint64_t all[] = {UINT64_MAX, 0, 7};
  const uint64_t repeated[] = {UINT64_MAX, UINT64_MAX, 8};
  group = (quorumkit_raft_configuration){.voters = all, .count = 3};
  assert(quorumkit_raft_can_lose(group, all, 3, 1));
  assert(!quorumkit_raft_can_lose(group, all, 3, UINT64_MAX));
  assert(!quorumkit_raft_can_lose(group, repeated, 3, 0));
  assert(!quorumkit_raft_can_lose(group, NULL, 0, 0));
  assert(!quorumkit_raft_can_lose(group, NULL, 3, 0));
  assert(!quorumkit_raft_can_lose(group, all, SIZE_MAX, 0));

  group.old_voters = repeated;
  group.old_count = 3;
  assert(!quorumkit_raft_can_lose(group, all, 3, 0));
  group.old_count = SIZE_MAX;
  assert(!quorumkit_raft_can_lose(group, all, 3, 0));

  group.old_count = 0;
  group.voters = repeated;
  assert(!quorumkit_raft_can_lose(group, all, 3, 0));
  group.count = SIZE_MAX;
  assert(!quorumkit_raft_can_lose(group, all, 3, 0));
  group.count = 0;
  assert(!quorumkit_raft_can_lose(group, all, 3, 0));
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
  check_margin();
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
