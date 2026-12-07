#ifndef QUORUMKIT_H
#define QUORUMKIT_H

#include <stdbool.h>
#include <stddef.h>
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

typedef struct {
  const uint64_t* data;
  size_t count;
} quorumkit_terms;

typedef struct {
  quorumkit_log_position base;
  quorumkit_terms terms;  // Indexed from base.index + 1.
  uint64_t committed;
} quorumkit_log_view;

typedef struct {
  uint64_t term;
  quorumkit_log_position previous;
  quorumkit_terms terms;
  uint64_t leader_commit;
} quorumkit_append_request;

typedef struct {
  quorumkit_hard_state hard_state;
  quorumkit_log_position last_log;
  bool accepted;
  // Valid when accepted. Keep this many local entries after the base. Then
  // append the request entries after skipping the matching prefix.
  size_t keep;
  size_t skip;
  uint64_t committed;
} quorumkit_append_result;

// Initialize once at startup. Call this API from that same thread.
bool quorumkit_initialize(void);

// Pass the recovered term, vote and log position. Returns NULL on failure.
quorumkit_replica* quorumkit_replica_create(quorumkit_hard_state hard_state, quorumkit_log_position last_log);
void quorumkit_replica_destroy(quorumkit_replica* replica);

// Check a prospective election without changing hard state.
bool quorumkit_pre_vote(const quorumkit_replica* replica, uint64_t term, quorumkit_log_position last_log);

// Update in-memory state. Persist any changed hard state before sending a reply.
quorumkit_vote_result quorumkit_request_vote(quorumkit_replica* replica, quorumkit_vote_request request);

// Pass the current log and commit index. A false return leaves state and
// result unchanged. A true return updates volatile state even on rejection.
// Persist the returned hard state and any log edit before replying. Stop the
// replica on a write error and recover it from storage.
bool quorumkit_append_entries(quorumkit_replica* replica, quorumkit_log_view log, quorumkit_append_request request,
                              quorumkit_append_result* result);

#ifdef __cplusplus
}
#endif

#endif
