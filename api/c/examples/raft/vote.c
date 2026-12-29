// Can the ferry office get a second vote from the front desk in term 8?
#include <stdio.h>

#include "quorumkit/raft.h"

int main(void) {
  const quorumkit_raft_log_position tip = {.term = 7, .index = 6};
  const quorumkit_raft_hard_state initial = {.term = 8};
  quorumkit_raft_replica* b = quorumkit_raft_replica_create(initial, tip);

  if (b == NULL) {
    return 1;
  }

  quorumkit_raft_vote_request request = {.term = 8, .candidate = 1, .last_log = tip};
  const quorumkit_raft_vote_result first = quorumkit_raft_request_vote(b, request);
  // This copy stands in for the disk write that must finish before a grant leaves.
  const quorumkit_raft_hard_state saved = first.hard_state;
  printf("A in term 8: %s\n", first.granted ? "yes" : "no");
  quorumkit_raft_replica_destroy(b);

  b = quorumkit_raft_replica_create(saved, tip);
  if (b == NULL) {
    return 1;
  }

  request.candidate = 3;
  const quorumkit_raft_vote_result second = quorumkit_raft_request_vote(b, request);
  printf("C in term 8: %s\n", second.granted ? "yes" : "no");

  request.term = 9;
  const quorumkit_raft_vote_result third = quorumkit_raft_request_vote(b, request);
  printf("C in term 9: %s\n", third.granted ? "yes" : "no");

  quorumkit_raft_replica_destroy(b);
  return 0;
}
