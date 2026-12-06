#ifndef QUORUMKIT_H
#define QUORUMKIT_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct quorumkit_replica quorumkit_replica;

typedef struct {
  uint64_t term;
  uint64_t voted_for;  // Valid when has_vote is true.
  bool has_vote;
} quorumkit_hard_state;

typedef struct {
  uint64_t term;
  uint64_t index;
} quorumkit_log_position;

typedef struct {
  uint64_t term;
  uint64_t candidate;
  quorumkit_log_position last_log;
} quorumkit_vote_request;

typedef struct {
  quorumkit_hard_state hard_state;
  bool granted;
} quorumkit_vote_result;

// Initialize once at startup. Call this API from that same thread.
bool quorumkit_initialize(void);

// Pass the recovered term, vote and log position. Returns NULL on failure.
quorumkit_replica* quorumkit_replica_create(quorumkit_hard_state hard_state, quorumkit_log_position last_log);
void quorumkit_replica_destroy(quorumkit_replica* replica);

// Update in-memory state. Persist any changed hard state before sending a reply.
quorumkit_vote_result quorumkit_request_vote(quorumkit_replica* replica, quorumkit_vote_request request);

#ifdef __cplusplus
}
#endif

#endif
