#ifndef QUORUMKIT_RAFT_H
#define QUORUMKIT_RAFT_H

#include <stddef.h>
#include <stdint.h>

#include "quorumkit/runtime.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct quorumkit_raft_replica quorumkit_raft_replica;

typedef struct {
  uint64_t term;
  uint64_t voted_for;  // Valid when has_vote is true.
  bool has_vote;
} quorumkit_raft_hard_state;

typedef struct {
  uint64_t term;
  uint64_t index;
} quorumkit_raft_log_position;

typedef struct {
  uint64_t term;
  uint64_t candidate;
  quorumkit_raft_log_position last_log;
} quorumkit_raft_vote_request;

typedef struct {
  quorumkit_raft_hard_state hard_state;
  bool granted;
} quorumkit_raft_vote_result;

typedef struct {
  const uint64_t* data;
  size_t count;
} quorumkit_raft_terms;

typedef struct {
  quorumkit_raft_log_position base;
  quorumkit_raft_terms terms;  // Indexed from base.index + 1.
  uint64_t committed;
} quorumkit_raft_log_view;

typedef struct {
  uint64_t term;
  quorumkit_raft_log_position previous;
  quorumkit_raft_terms terms;
  uint64_t leader_commit;
} quorumkit_raft_append_request;

typedef struct {
  quorumkit_raft_hard_state hard_state;
  quorumkit_raft_log_position last_log;
  bool accepted;
  // Valid when accepted. Keep this many local entries after the base. Then
  // append the request entries after skipping the matching prefix.
  size_t keep;
  size_t skip;
  uint64_t committed;
} quorumkit_raft_append_result;

typedef enum {
  QUORUMKIT_RAFT_FOLLOWER = 0,
  QUORUMKIT_RAFT_CANDIDATE = 1,
  QUORUMKIT_RAFT_LEADER = 2,
} quorumkit_raft_role;

typedef struct {
  quorumkit_raft_hard_state hard_state;
  quorumkit_raft_log_position last_log;
  quorumkit_raft_role role;
  uint64_t pre_vote_term;  // Zero when no pre-vote is in progress.
  uint64_t pre_vote_round;
} quorumkit_raft_status;

typedef struct {
  const uint64_t* voters;
  size_t count;
  const uint64_t* old_voters;
  size_t old_count;  // Zero for a stable configuration.
} quorumkit_raft_configuration;

typedef struct {
  uint64_t peer;
  uint64_t index;
} quorumkit_raft_match;

typedef struct {
  uint64_t peer;
  uint64_t request_term;
  uint64_t term;
  bool granted;
} quorumkit_raft_vote_reply;

// Create attaches the calling thread. Create, use and destroy a replica
// on one thread. Pass the recovered term, vote and log position.
// Returns NULL on failure.
quorumkit_raft_replica* quorumkit_raft_replica_create(quorumkit_raft_hard_state hard_state,
                                                      quorumkit_raft_log_position last_log);
void quorumkit_raft_replica_destroy(quorumkit_raft_replica* replica);
quorumkit_raft_status quorumkit_raft_get_status(const quorumkit_raft_replica* replica);

// Start a pre-vote round without writing a vote. Use a new round number
// for each try. A self quorum can start the election in this call.
// Persist any changed term and vote before sending requests.
bool quorumkit_raft_begin_pre_campaign(quorumkit_raft_replica* replica, quorumkit_raft_configuration configuration,
                                       uint64_t self, uint64_t max_term, uint64_t round);
quorumkit_raft_status quorumkit_raft_receive_pre_vote_reply(quorumkit_raft_replica* replica, uint64_t round,
                                                            quorumkit_raft_vote_reply reply);

// Start after the host's pre-vote checks. Persist the new term and self vote
// before sending requests or acting as leader. False leaves state unchanged.
bool quorumkit_raft_begin_campaign(quorumkit_raft_replica* replica, quorumkit_raft_configuration configuration,
                                   uint64_t self, uint64_t max_term);

// Pass the term of the sent request separately from the remote reply term.
// Persist any term change before sending more requests.
quorumkit_raft_status quorumkit_raft_receive_vote_reply(quorumkit_raft_replica* replica,
                                                        quorumkit_raft_vote_reply reply);

// Observe a term from an authenticated peer. Only a higher term changes
// state. Persist the resulting hard state before handling another event.
quorumkit_raft_status quorumkit_raft_observe_term(quorumkit_raft_replica* replica, uint64_t term);

// Accept a leader in the current term or a later one. Sync any term change
// before acknowledging the leader or starting a snapshot download.
quorumkit_raft_status quorumkit_raft_hear_leader(quorumkit_raft_replica* replica, uint64_t term);

// Install a snapshot ahead of commit. Pass the local term at its index, or
// zero if missing. A true result commits through the snapshot position.
// Publish the snapshot before removing old log records. A false result
// leaves state and output unchanged.
bool quorumkit_raft_install_snapshot(quorumkit_raft_replica* replica, uint64_t committed,
                                     quorumkit_raft_log_position snapshot, uint64_t boundary_term, bool* keep_suffix);

// Reserve one leader entry. Write it at the returned position before using
// the position in an RPC or commit. False leaves state and output unchanged.
bool quorumkit_raft_append_local(quorumkit_raft_replica* replica, uint64_t max_index,
                                 quorumkit_raft_log_position* position);

// The stable list the operator read before planning a change.
typedef struct {
  uint64_t term;
  uint64_t configuration_index;
  const uint64_t* voters;
  size_t count;
} quorumkit_raft_change_guard;

typedef enum {
  QUORUMKIT_RAFT_CHANGE_REJECTED = 0,
  QUORUMKIT_RAFT_CHANGE_BUSY = 1,
  QUORUMKIT_RAFT_CHANGE_READY = 2,
} quorumkit_raft_change_result;

// Check the group name first. Pass the latest configuration index on
// disk, including a snapshot that covers the last change. Set busy during
// catch-up or transfer. On READY reserve the change on this thread before
// another event. Drop the reservation on stepdown. This call is read-only.
quorumkit_raft_change_result quorumkit_raft_check_change(const quorumkit_raft_replica* replica, uint64_t committed,
                                                         uint64_t configuration_index, bool busy,
                                                         quorumkit_raft_change_guard expected);

// Check proposed voters against the leader's log. Pass confirmed durable
// matches only. A new voter with no match is still catching up.
bool quorumkit_raft_membership_caught_up(const quorumkit_raft_replica* replica, const uint64_t* voters,
                                         size_t voter_count, const quorumkit_raft_match* matches, size_t match_count);

// Use a barrier at or before the leader's log tip. Every added voter still
// needs a confirmed durable match at or beyond the barrier.
bool quorumkit_raft_membership_caught_up_through(const quorumkit_raft_replica* replica, uint64_t barrier,
                                                 const uint64_t* voters, size_t voter_count,
                                                 const quorumkit_raft_match* matches, size_t match_count);

// Reserve a joint configuration entry with the given new voters. Pass an
// empty list to reserve a final entry for the new voters in the joint entry.
// Call with no pending log entries. Sync the record before using the position
// or checking commit. False leaves state and output unchanged.
bool quorumkit_raft_append_membership(quorumkit_raft_replica* replica, uint64_t committed, uint64_t max_index,
                                      const uint64_t* voters, size_t count, quorumkit_raft_log_position* position);

// Report the accepted commit index. A removed leader becomes a follower
// once the final configuration entry commits.
quorumkit_raft_status quorumkit_raft_membership_committed(quorumkit_raft_replica* replica, uint64_t committed);

// A single voter list is stable once its entry commits. Pass the snapshot
// index if it covers the last change. Set joint when both lists apply.
// This checks the log only. False also covers runtime setup failure.
bool quorumkit_raft_configuration_stable(uint64_t configuration_index, uint64_t committed, bool joint);

// Could the available peers still form a quorum if up to `losses` of
// them failed? Check both sides of a joint configuration. Each voter list
// needs distinct IDs. Ignore repeated IDs and outsiders in available.
// This planning check borrows the arrays for the call and contacts no
// replica. False includes invalid input and runtime setup failure.
bool quorumkit_raft_can_lose(quorumkit_raft_configuration configuration, const uint64_t* available, size_t count,
                             uint64_t losses);

// Query the active leader's quorum without changing the replica. The result
// is false outside the leader role. Pass the local peer if it counts as a
// contact. Returns false on invalid arguments and leaves the result unchanged.
bool quorumkit_raft_has_leader_quorum(const quorumkit_raft_replica* replica, const uint64_t* contacts, size_t count,
                                      bool* has_quorum);

// Step down if the contacts do not form a quorum of the active voters.
// Include the local peer in contacts. This check does not grant a lease.
bool quorumkit_raft_check_leader_quorum(quorumkit_raft_replica* replica, const uint64_t* contacts, size_t count,
                                        quorumkit_raft_status* status);

// Use the active configuration to check commit. Pass one durable match
// per peer and all local terms after the commit position. On a follower or
// candidate the returned index stays at committed.index.
bool quorumkit_raft_leader_commit(const quorumkit_raft_replica* replica, quorumkit_raft_log_position committed,
                                  quorumkit_raft_terms terms, const quorumkit_raft_match* matches, size_t count,
                                  uint64_t* index);

// Check a prospective election without changing hard state.
bool quorumkit_raft_pre_vote(const quorumkit_raft_replica* replica, uint64_t term,
                             quorumkit_raft_log_position last_log);

// Update in-memory state. Persist any changed hard state before sending a reply.
quorumkit_raft_vote_result quorumkit_raft_request_vote(quorumkit_raft_replica* replica,
                                                       quorumkit_raft_vote_request request);

// Pass the current log and commit index. A false return leaves state and
// result unchanged. A true return updates volatile state even on rejection.
// Persist the returned hard state and any log edit before replying. Stop the
// replica on a write error and recover it from storage.
bool quorumkit_raft_append_entries(quorumkit_raft_replica* replica, quorumkit_raft_log_view log,
                                   quorumkit_raft_append_request request, quorumkit_raft_append_result* result);

// Return the next state and write plan without changing replica. The caller
// owns the returned handle. Do not use it for protocol steps until the term,
// vote and log changes are durable. NULL means invalid input or allocation
// failure and leaves result unchanged.
quorumkit_raft_replica* quorumkit_raft_prepare_append(const quorumkit_raft_replica* replica,
                                                      quorumkit_raft_log_view log,
                                                      quorumkit_raft_append_request request,
                                                      quorumkit_raft_append_result* result);

// Select a retry index after a rejected append. Pass zero for a missing
// hint. follower_next is one past the follower's reported last index.
// Returns zero if next is not past matched or thread setup fails.
uint64_t quorumkit_raft_append_retry_index(uint64_t next, uint64_t matched, uint64_t follower_next,
                                           uint64_t conflict_next);

#ifdef __cplusplus
}
#endif

#endif
