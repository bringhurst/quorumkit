#ifndef QUORUMKIT_RAFT_PEER_H
#define QUORUMKIT_RAFT_PEER_H

#include "quorumkit/raft.h"
#include "quorumkit/raft/policy.h"

#ifdef __cplusplus
extern "C" {
#endif

// The front desk saved Steve. Can it reply to Alice yet? Apply the
// command when the driver reports the commit. Saving the entry and
// learning the commit can take separate calls (Raft, section 5.3).
typedef struct quorumkit_raft_peer quorumkit_raft_peer;
typedef struct quorumkit_raft_write quorumkit_raft_write;

typedef enum {
  QUORUMKIT_RAFT_PEER_OK,
  QUORUMKIT_RAFT_PEER_EMPTY,
  QUORUMKIT_RAFT_PEER_INVALID,      // Bad argument, packet, sender or ticket.
  QUORUMKIT_RAFT_PEER_NOT_LEADER,   // The peer refused this proposal.
  QUORUMKIT_RAFT_PEER_NEEDS_DRAIN,  // Finish the previous event first.
  QUORUMKIT_RAFT_PEER_STOPPED,      // Close the peer. A write may have committed.
  QUORUMKIT_RAFT_PEER_UNAVAILABLE,  // This SDK was built without the TLS transport.
  QUORUMKIT_RAFT_PEER_CONFIG,       // Check the roster, keys and TLS provider.
  QUORUMKIT_RAFT_PEER_LISTEN,       // Cannot bind the local address.
  QUORUMKIT_RAFT_PEER_BUSY,         // Finish earlier work before trying again.
  QUORUMKIT_RAFT_PEER_STALE,        // Read the membership again.
  QUORUMKIT_RAFT_PEER_PENDING,      // Keep driving the voter and check again.
  QUORUMKIT_RAFT_PEER_UNKNOWN,      // An admitted write or change may have committed.
  QUORUMKIT_RAFT_PEER_CANCELLED,    // The queued write will never be proposed.

  // Compare the encoded state size with QUORUMKIT_RAFT_MAX_SNAPSHOT_BYTES.
  QUORUMKIT_RAFT_PEER_SNAPSHOT_TOO_LARGE,
} quorumkit_raft_peer_result;

typedef struct {
  const uint8_t* data;
  size_t size;
} quorumkit_raft_bytes;

// Keep this ticket with the local call. Only its issuing handle can
// consume it. Discard outstanding calls when the process exits.
typedef struct {
  uint64_t instance;
  uint64_t number;
} quorumkit_raft_ticket;

typedef enum {
  QUORUMKIT_RAFT_APPLY,
  QUORUMKIT_RAFT_RESTORE,
  QUORUMKIT_RAFT_SEND,
  QUORUMKIT_RAFT_PREPARE_IMAGE,
} quorumkit_raft_effect_kind;

typedef struct {
  quorumkit_raft_effect_kind kind;
  quorumkit_raft_bytes bytes;
  quorumkit_raft_log_position position;  // APPLY, PREPARE_IMAGE and RESTORE
  const char* destination;               // SEND
  quorumkit_raft_ticket ticket;          // SEND and PREPARE_IMAGE
} quorumkit_raft_effect;

typedef struct {
  uint64_t term;
  uint64_t committed;
  uint64_t applied;
  uint64_t deadline_ms;
  bool leader_ready;
} quorumkit_raft_peer_view;

// The last command or snapshot the host finished on this open. Both
// numbers are zero until the host finishes its first update. A no-op or
// voter change can advance peer_view.applied without an application call.
typedef struct {
  const char* group;
  quorumkit_raft_log_position last_update;
} quorumkit_raft_application_progress;

// A checked file can still be waiting for the application. Keep an
// incoming install separate from the image found on an ordinary reopen.
enum {
  QUORUMKIT_RAFT_IMAGE_IDLE,
  QUORUMKIT_RAFT_IMAGE_CHECK_REOPEN,
  QUORUMKIT_RAFT_IMAGE_CHECK_INSTALL,
  QUORUMKIT_RAFT_IMAGE_ACTIVATE_REOPEN,
  QUORUMKIT_RAFT_IMAGE_ACTIVATE_INSTALL,
  QUORUMKIT_RAFT_IMAGE_REOPEN_FAILED,
  QUORUMKIT_RAFT_IMAGE_INSTALL_FAILED
};

// Last complete driver view in this open. Each index includes the
// entry at that position. first_index names the first visible suffix
// position, one past the snapshot, even when the suffix is empty.
typedef struct {
  quorumkit_raft_log_position snapshot;
  quorumkit_raft_log_position tip;
  uint64_t first_index;
  uint64_t committed;
  uint64_t applied;  // Includes no-ops and updates still waiting on the host.
} quorumkit_raft_log_progress;

// This copy owns no pointers. Zero positions mean no such update on
// this open. A failure can leave the disk ahead of the last known view.
typedef struct {
  bool stopped;
  bool needs_drain;
  bool has_log;        // False until reopen passes the application check.
  uint8_t image_step;  // QUORUMKIT_RAFT_IMAGE_*
  quorumkit_raft_log_progress log;
  quorumkit_raft_log_position image;  // Candidate for the indicated step, zero when idle.
  quorumkit_raft_log_position last_restore;
  quorumkit_raft_log_position last_update;
} quorumkit_raft_diagnostics;

// One remote offer can finish without a second publication. READY says
// the driver queued RESTORE. Check activated for the host's completion.
enum {
  QUORUMKIT_RAFT_OFFER_NONE,
  QUORUMKIT_RAFT_OFFER_CHECKING,
  QUORUMKIT_RAFT_OFFER_REFUSED,
  QUORUMKIT_RAFT_OFFER_COVERED,
  QUORUMKIT_RAFT_OFFER_FAILED,
  QUORUMKIT_RAFT_OFFER_READY
};

enum {
  QUORUMKIT_RAFT_INSTALL_NOT_WRITTEN,
  QUORUMKIT_RAFT_INSTALL_UNCHANGED,
  QUORUMKIT_RAFT_INSTALL_UNCERTAIN,
  QUORUMKIT_RAFT_INSTALL_PUBLISHED
};

enum { QUORUMKIT_RAFT_SUFFIX_UNDECIDED, QUORUMKIT_RAFT_SUFFIX_KEEP, QUORUMKIT_RAFT_SUFFIX_DISCARD };

enum {
  QUORUMKIT_RAFT_EDIT_NONE,
  QUORUMKIT_RAFT_EDIT_PUBLISHED,
  QUORUMKIT_RAFT_EDIT_TRUNCATED,
  QUORUMKIT_RAFT_EDIT_COMPACTED,
  QUORUMKIT_RAFT_EDIT_LOAD_RETURNED
};

// Each counter starts at zero on open and stops at UINT64_MAX. A local
// reopen counts only in reopened. Only complete, checked offers count.
typedef struct {
  uint64_t offers;
  uint64_t image_bytes;  // Encoded records including retries, excluding route headers.
  uint64_t refused;
  uint64_t covered;
  uint64_t validated;  // The host returned the candidate ticket.
  uint64_t published;
  uint64_t ready;                      // The native load queued RESTORE.
  uint64_t activated;                  // The host finished RESTORE on an install.
  uint64_t reopened;                   // The host finished RESTORE on reopen.
  quorumkit_raft_log_position latest;  // Most recent remote offer, zero before the first.
  uint8_t outcome;                     // QUORUMKIT_RAFT_OFFER_*

  // A covered retry or refusal leaves the previous install here. A new
  // validated candidate clears these fields before the first store call.
  uint8_t publication;  // QUORUMKIT_RAFT_INSTALL_*
  uint8_t suffix;       // QUORUMKIT_RAFT_SUFFIX_*
  uint8_t through;      // Last completed QUORUMKIT_RAFT_EDIT_* step.
  quorumkit_raft_log_position cut;
  uint64_t first_index;  // First visible position before that edit, zero if undecided.
} quorumkit_raft_installations;

// Outgoing whole native snapshot packets on this open voter. Count the
// route, term and image. A retry repeats a cut on the same replication
// row. A term change or removal ends that row. No payloads are borrowed.
typedef struct {
  uint64_t encoded;
  uint64_t request_bytes;
  uint64_t peak_request_bytes;
  uint64_t retries;
  uint64_t retry_bytes;
  uint64_t outstanding;                // The host has yet to complete these tickets.
  uint64_t replies;                    // Decoded replies, including refusals and late answers.
  uint64_t no_reply;                   // Failed calls, including malformed replies.
  uint64_t paced;                      // Checks deferred before encoding by the byte limit.
  bool saturated;                      // At least one total stopped at UINT64_MAX.
  quorumkit_raft_log_position latest;  // Last encoded cut. Zero before the first.
} quorumkit_raft_snapshot_transfers;

typedef struct {
  const char* const* names;
  size_t count;
} quorumkit_raft_peer_names;

// The applied lists can still require two majorities when the leader
// already has the final list on disk. The target names its current goal,
// including any learners waiting to catch up (Raft, section 6).
typedef struct {
  const char* group;
  uint64_t term;
  uint64_t applied;
  uint64_t configuration_index;  // Last applied voter entry or snapshot base.
  quorumkit_raft_peer_names voters;
  quorumkit_raft_peer_names old_voters;
  quorumkit_raft_peer_names target;
} quorumkit_raft_membership;

// A read belongs to one open peer. Numbering starts at one on each open.
typedef struct {
  uint64_t instance;
  uint64_t number;
} quorumkit_raft_quorum_read;

typedef struct {
  uint64_t instance;
  uint64_t number;
} quorumkit_raft_membership_read;

typedef struct {
  uint64_t instance;
  uint64_t number;
} quorumkit_raft_voter_change;

// Pair a successful APPLY or RESTORE with the group that produced it.
// The index starts at one and includes configuration entries and no-ops.
// A new history needs a new group name, even on the same machines.
typedef struct {
  const char* group;
  quorumkit_raft_log_position position;
} quorumkit_raft_commit_position;

typedef enum {
  QUORUMKIT_RAFT_BOOTSTRAP = 1,
  QUORUMKIT_RAFT_JOIN_AS_LEARNER = 2,
  QUORUMKIT_RAFT_REOPEN = 3
} quorumkit_raft_start;

typedef struct {
  const char* group;
  const char* local;
  const char* directory;
  quorumkit_raft_start start;
  quorumkit_raft_peer_names voters;  // Only for BOOTSTRAP. Otherwise use {NULL, 0}.
  // A stable name for the state encoding and retry rules. Use NULL to
  // disable capture and restore. Every voter must use the same format.
  const char* snapshot_format;
} quorumkit_raft_peer_options;

// Open one voter on the calling thread. Use and close it on that thread.
// Use a private directory per voter. Create once with 1 to 512 distinct
// voters including local. Reopen reads the saved identity and voters.
// Use names of 1 to 256 UTF-8 bytes. A C string ends at the first NUL.
// Pass a monotonic clock in milliseconds.
// Only OK sets an output. A failed open leaves the store for inspection.
// Borrow options for this call. Start a learner with its own store and
// route. Use REOPEN on every restart, including during catch-up.
quorumkit_raft_peer_result quorumkit_raft_peer_open(const quorumkit_raft_peer_options* options, uint64_t now_ms,
                                                    quorumkit_raft_peer** out);
void quorumkit_raft_peer_close(quorumkit_raft_peer* peer);

// Permanently retire a closed store after removing local. Serialize this
// operation with membership changes. Pass a fresh, stable membership read
// from the leader after removal. The disk cannot detect an unseen rejoin.
// Never reuse the peer name. Keep the log, vote and snapshot for inspection.
// STALE asks for another membership read. STOPPED includes a locked store
// or a failed sync. Retry after checking the store. OK survives restart and
// can be repeated. The strings and membership are borrowed for this call.
quorumkit_raft_peer_result quorumkit_raft_peer_retire(const char* local, const char* directory,
                                                      const quorumkit_raft_membership* current);

// After opening and after each event call next through EMPTY. Restore a
// snapshot or apply each command in order before sending requests or the
// reply. Close on application failure. Output bytes and names last until
// the next event or close. Copy anything needed for asynchronous I/O.
quorumkit_raft_peer_result quorumkit_raft_peer_next(quorumkit_raft_peer* peer, quorumkit_raft_effect* out);

// On PREPARE_IMAGE, decode the state into a private candidate. Close on
// failure. On success pass its ticket once. The borrowed bytes expire at
// this call. Continue next and activate the candidate only on RESTORE.
// RESTORE carries the position and no bytes. A failed activation stops
// the peer. Close without requesting a reply.
quorumkit_raft_peer_result quorumkit_raft_peer_prepared(quorumkit_raft_peer* peer, quorumkit_raft_ticket ticket);
quorumkit_raft_peer_result quorumkit_raft_peer_inspect(quorumkit_raft_peer* peer, quorumkit_raft_peer_view* out);

// Copy local progress on the opening thread, including during a drain
// and after STOPPED. This cannot acknowledge an effect or release a
// reply. A read of this view gives no authority to serve a client.
quorumkit_raft_peer_result quorumkit_raft_peer_diagnostics(const quorumkit_raft_peer* peer,
                                                           quorumkit_raft_diagnostics* out);

// Copy local install counts during drain or after STOPPED. This
// cannot acknowledge an update. Take a fresh copy on each new open.
quorumkit_raft_peer_result quorumkit_raft_peer_installations(const quorumkit_raft_peer* peer,
                                                             quorumkit_raft_installations* out);

// For failure reports. Copy the group before close. This call works after
// STOPPED and during a drain. Asking for the next effect confirms the
// previous APPLY or RESTORE. If application fails, read progress and close
// without asking for another effect. Later commands may have committed.
quorumkit_raft_peer_result quorumkit_raft_peer_progress(quorumkit_raft_peer* peer,
                                                        quorumkit_raft_application_progress* out);

// Inspect the handoff on this peer. The last leader seen in the current
// term is a routing hint. NULL means no leader is known. Copy the name
// before the next event or close. Read the term with inspect in this turn.
quorumkit_raft_peer_result quorumkit_raft_peer_leadership(quorumkit_raft_peer* peer, const char** known_leader,
                                                          bool* transferring);

// Ask another voter to campaign after it catches up. A stale term returns
// NOT_LEADER. The current leader cannot target itself. OK starts the attempt.
// Keep driving Raft until this peer hears from the target in a later term
// or the caller's deadline passes. Stopping the wait leaves Raft running.
quorumkit_raft_peer_result quorumkit_raft_peer_transfer(quorumkit_raft_peer* peer, uint64_t now_ms, uint64_t term,
                                                        const char* target);

// Tick by the next deadline. Only a ready leader can accept a command.
// Submit borrows up to 64 MiB and returns its proposed log position.
// Match term, index and bytes at APPLY to find the result. A timeout or
// a change of leader after admission leaves the outcome unknown.
quorumkit_raft_peer_result quorumkit_raft_peer_tick(quorumkit_raft_peer* peer, uint64_t now_ms);
quorumkit_raft_peer_result quorumkit_raft_peer_submit(quorumkit_raft_peer* peer, uint64_t now_ms, uint64_t term,
                                                      quorumkit_raft_bytes command, quorumkit_raft_log_position* out);

// Copy up to 64 MiB for the host's queue. Pass the current leader term
// and one absolute deadline in monotonic milliseconds for the whole call.
// The host controls queue size and order. Keep the write on this open
// peer. OK gives the caller one write to close, even if the peer stops.
quorumkit_raft_peer_result quorumkit_raft_peer_queue_write(quorumkit_raft_peer* peer, uint64_t term,
                                                           uint64_t deadline_ms, quorumkit_raft_bytes command,
                                                           quorumkit_raft_write** out);

// Start once on the owner thread. OK gives the proposed position, even
// if the caller stopped waiting during the save. Drain even on refusal.
// Match term, index and command at APPLY and keep the application result
// for this request. A timeout before admission returns CANCELLED.
quorumkit_raft_peer_result quorumkit_raft_peer_start_write(quorumkit_raft_peer* peer, uint64_t now_ms,
                                                           quorumkit_raft_write* write,
                                                           quorumkit_raft_log_position* out);

// Check on the owner thread after draining. On OK return the saved result
// with this position. Copy group before closing the peer. Drive on PENDING.
// A term change or deadline after admission leaves the outcome UNKNOWN.
// On STOPPED or a failed callback, cancel the wait before closing.
quorumkit_raft_peer_result quorumkit_raft_peer_check_write(quorumkit_raft_peer* peer, uint64_t now_ms,
                                                           quorumkit_raft_write* write,
                                                           quorumkit_raft_commit_position* out);

// Cancel from any thread. CANCELLED is safe to retry. On UNKNOWN look up
// the request ID before retrying. OK means check_write already confirmed
// application. The first answer stands. Close on any thread once all calls
// on this write have returned. Closing the write leaves the peer running.
quorumkit_raft_peer_result quorumkit_raft_write_cancel(quorumkit_raft_write* write);
void quorumkit_raft_write_close(quorumkit_raft_write* write);

// Read through a known commit on any voter in the group. Use a position
// from application or check_change. Never pass a proposal alone. A snapshot
// covers earlier commits without keeping their terms. Borrow group for this
// call. INVALID includes a foreign group. Drive the peer again on PENDING.
// OK lets the host read local state. Later writes may already have applied.
quorumkit_raft_peer_result quorumkit_raft_peer_check_applied(quorumkit_raft_peer* peer,
                                                             quorumkit_raft_commit_position commit);

// Start after the caller asks to read. Only replies to new probes count.
// A successful start replaces the previous application read on this peer.
// Drain the event. Keep driving the peer while check_read returns PENDING.
quorumkit_raft_peer_result quorumkit_raft_peer_begin_read(quorumkit_raft_peer* peer, uint64_t now_ms, uint64_t term,
                                                          quorumkit_raft_quorum_read* read);

// OK consumes this read. Read the applied state before the next event.
// Start over if the term or voter list changed (NOT_LEADER), or if the
// leader is handing off (BUSY). A replaced or spent ticket is INVALID.
quorumkit_raft_peer_result quorumkit_raft_peer_check_read(quorumkit_raft_peer* peer, quorumkit_raft_quorum_read read);

// Ask the leader for a fresh view. Drain the event and drive the peer
// while check_membership returns PENDING. Checking again returns the
// same answer. Each new read replaces the previous read. Copy names
// and arrays before the next read or close.
quorumkit_raft_peer_result quorumkit_raft_peer_read_membership(quorumkit_raft_peer* peer, uint64_t now_ms,
                                                               uint64_t term, quorumkit_raft_membership_read* read);
quorumkit_raft_peer_result quorumkit_raft_peer_check_membership(quorumkit_raft_peer* peer,
                                                                quorumkit_raft_membership_read read,
                                                                quorumkit_raft_membership* out);

// Start one change from a stable view. Let the new learner catch up.
// Both calls check the approved group, term, configuration index and voters
// when reserving the change. Drain the event even on refusal.
quorumkit_raft_peer_result quorumkit_raft_peer_add_voter(quorumkit_raft_peer* peer, uint64_t now_ms,
                                                         const quorumkit_raft_membership* expected, const char* learner,
                                                         quorumkit_raft_voter_change* change);
quorumkit_raft_peer_result quorumkit_raft_peer_remove_voter(quorumkit_raft_peer* peer, uint64_t now_ms,
                                                            const quorumkit_raft_membership* expected,
                                                            const char* voter, quorumkit_raft_voter_change* change);

// Keep driving the peer while PENDING. OK names the final applied entry.
// Copy the group before close. The next admitted change replaces this
// result. On UNKNOWN or a caller timeout, read membership on the current
// leader before taking further action. Stopping the wait leaves Raft running.
quorumkit_raft_peer_result quorumkit_raft_peer_check_change(quorumkit_raft_peer* peer,
                                                            quorumkit_raft_voter_change change,
                                                            quorumkit_raft_commit_position* out);

// To use the SDK transport, connect after draining the open and before
// the first driver event. The peer owns the listener until close. Use a
// separate directory for the TLS roster and keys. Allow 1 to 60000 ms
// per exchange. See quorumkit/transport.h for the directory layout.
quorumkit_raft_peer_result quorumkit_raft_peer_connect(quorumkit_raft_peer* peer, const char* directory,
                                                       uint32_t timeout_ms);

// Wait for a packet or the next timer for at most wait_ms. Zero polls.
// Sample the monotonic clock again for step. Then call next through EMPTY.
// Connected voters handle SEND and replies after the last application
// update. Close on a failed apply to withhold the reply.
quorumkit_raft_peer_result quorumkit_raft_peer_wait(quorumkit_raft_peer* peer, uint64_t now_ms, uint32_t wait_ms);
quorumkit_raft_peer_result quorumkit_raft_peer_step(quorumkit_raft_peer* peer, uint64_t now_ms);

// For a host transport, leave the voter disconnected and handle SEND.
// Authenticate each sender against the roster before delivery. Take its
// name from the connection. Borrow packets up to 68 MiB for this call.
// On OK drain next and take the reply once before starting another event.
quorumkit_raft_peer_result quorumkit_raft_peer_deliver(quorumkit_raft_peer* peer, uint64_t now_ms, const char* sender,
                                                       quorumkit_raft_bytes request);

// NEEDS_DRAIN until the last APPLY or RESTORE succeeds and the caller
// asks for the next effect. Close on application failure. EMPTY means
// no reply is waiting. On OK borrow the bytes until the next event or close.
quorumkit_raft_peer_result quorumkit_raft_peer_take_reply(quorumkit_raft_peer* peer, quorumkit_raft_bytes* reply);

// Complete each SEND once with the destination's reply or zero bytes on
// failure or timeout. A late reply to a finished call has no effect.
quorumkit_raft_peer_result quorumkit_raft_peer_complete(quorumkit_raft_peer* peer, uint64_t now_ms, const char* sender,
                                                        quorumkit_raft_ticket ticket, quorumkit_raft_bytes reply);

// One local decision and the exact prefix it measured. Count entries
// from snapshot.index + 1 through applied, then through tip.index.
// A zero latest_change means no command or voter entry above the cut.
typedef struct {
  quorumkit_raft_snapshot_plan decision;
  quorumkit_raft_log_position snapshot;
  quorumkit_raft_log_position tip;
  uint64_t applied;
  uint64_t applied_bytes;
  uint64_t waiting_bytes;
  uint64_t latest_change;
  uint64_t oldest_ms;
  bool has_bytes;
  bool has_oldest;
} quorumkit_raft_snapshot_advice;

// Check between events on a peer with a snapshot reader. Pass the
// requested clock reading and one QUORUMKIT_RAFT_SNAPSHOT_* request.
// A query never advances the clock or writes an image. After any other
// event sample again before starting a save. Only OK sets out.
quorumkit_raft_peer_result quorumkit_raft_peer_plan_snapshot(quorumkit_raft_peer* peer, uint64_t now_ms,
                                                             const quorumkit_raft_snapshot_policy* policy,
                                                             uint8_t request, quorumkit_raft_snapshot_advice* out);

// Read on the opening thread, even during a drain or after STOPPED.
// This does not release effects. A reply alone proves no activation.
// Only OK sets out.
quorumkit_raft_peer_result quorumkit_raft_peer_snapshot_transfers(const quorumkit_raft_peer* peer,
                                                                  quorumkit_raft_snapshot_transfers* out);

// Set the outbound snapshot rate once on this open voter after draining
// its effects. Start with a full burst. Charge each whole native request,
// including retries. A 68 MiB burst covers the largest legal packet.
// Use positive values with burst_bytes <= UINT64_MAX / 1000. An invalid
// or repeated setting leaves the prior rate alone. Off on every reopen.
quorumkit_raft_peer_result quorumkit_raft_peer_pace_snapshot_transfers(quorumkit_raft_peer* peer,
                                                                       uint64_t bytes_per_second, uint64_t burst_bytes);

// Share one snapshot allowance across voters in this process. Use
// separate pools for sending and receiving. The first attachment
// chooses the direction for the lifetime of the pool.
// Each offer costs one checked image plus packet_copies times the exact
// packet size. Include the native packet, bridge and transport copies.
// Give ordinary traffic, ingress queues and application state separate capacity.
typedef struct quorumkit_raft_transfer_pool quorumkit_raft_transfer_pool;
typedef struct quorumkit_raft_transfer_hold quorumkit_raft_transfer_hold;
typedef struct {
  uint32_t jobs;           // 1 to 4096 concurrent offers.
  uint64_t memory_bytes;   // Allow 68 MiB per copy plus 68 MiB for the image.
  uint32_t packet_copies;  // At least two, including the native packet.
  uint32_t turn_ms;        // Positive. Allow a waiting voter time to wake.
  bool shared_ticks;       // Only for voters on one virtual millisecond clock.
} quorumkit_raft_transfer_limits;

// Only OK sets out. Close after the last attach and reading. Attached
// voters keep the pool alive and start without a pool on the next open.
quorumkit_raft_peer_result quorumkit_raft_transfer_pool_open(const quorumkit_raft_transfer_limits* limits,
                                                             quorumkit_raft_transfer_pool** out);
void quorumkit_raft_transfer_pool_close(quorumkit_raft_transfer_pool* pool);

// One pool since creation. Count charged payload bytes, including the
// configured copies. The two peaks can occur at different times.
typedef struct {
  uint64_t jobs;
  uint64_t bytes;
  uint64_t peak_jobs;
  uint64_t peak_bytes;
  uint64_t waiting;  // Voters with a place in line for the next check.
} quorumkit_raft_transfer_usage;

// Read from any thread before closing the handle. The reader never
// competes for a transfer slot. EMPTY means no coherent sample was
// available during a change or after counter exhaustion. Only OK sets out.
quorumkit_raft_peer_result quorumkit_raft_transfer_pool_read(const quorumkit_raft_transfer_pool* pool,
                                                             quorumkit_raft_transfer_usage* out);

// Attach once after draining and before the first offer. Retry on the
// ordinary heartbeat when no slot fits. Up to 4096 senders can wait in
// order. A silent sender loses its turn after turn_ms with room to send.
quorumkit_raft_peer_result quorumkit_raft_peer_share_snapshot_transfers(quorumkit_raft_peer* peer,
                                                                        const quorumkit_raft_transfer_pool* pool);

// Attach once after draining and before receiving the first offer. A
// new install holds a slot from the checked request through private
// decoding and publication. Without a slot the voter can still save a
// higher term, refuse the install or acknowledge an already covered cut.
// Reopen uses its own recovery allowance. Only OK changes the voter.
quorumkit_raft_peer_result quorumkit_raft_peer_share_snapshot_installs(quorumkit_raft_peer* peer,
                                                                       const quorumkit_raft_transfer_pool* pool);

// Call on the latest SEND before advancing the cursor. EMPTY means this
// packet uses no pool. Only OK sets out. Keep the hold with any copies
// that can outlive completion or voter close. Release on any thread after
// the last copy is gone. The hold owns credit only, never the packet.
quorumkit_raft_peer_result quorumkit_raft_peer_hold_transfer(const quorumkit_raft_peer* peer,
                                                             quorumkit_raft_ticket ticket,
                                                             quorumkit_raft_transfer_hold** out);
void quorumkit_raft_transfer_hold_close(quorumkit_raft_transfer_hold* hold);

// One outcome for each local snapshot request that reached the owner.
// Caller errors such as a stale clock or an unfinished drain do not count.
enum {
  QUORUMKIT_RAFT_SAVE_COMPLETE = 1,  // Published and finished the prefix edit.
  QUORUMKIT_RAFT_SAVE_NO_READER,
  QUORUMKIT_RAFT_SAVE_TOO_LARGE,
  QUORUMKIT_RAFT_SAVE_REFUSED,  // No new cut available.
  QUORUMKIT_RAFT_SAVE_SELECTION_FAILED,
  QUORUMKIT_RAFT_SAVE_ENCODING_FAILED,
  QUORUMKIT_RAFT_SAVE_UNCHANGED,            // The new name did not reach disk.
  QUORUMKIT_RAFT_SAVE_UNCERTAIN,            // Either image may survive.
  QUORUMKIT_RAFT_SAVE_PUBLISHED_INCOMPLETE  // The image is durable. Check the log on reopen.
};

// The owner clock can be virtual. Durations are elapsed host nanoseconds.
// Encoding and publication are parts of elapsed_ns. A step that never
// started has zero duration. A successful step can also take zero ticks.
typedef struct {
  uint8_t result;                   // QUORUMKIT_RAFT_SAVE_*
  uint8_t trigger;                  // QUORUMKIT_RAFT_PLAN_* at admission. Direct saves use MANUAL.
  quorumkit_raft_log_position cut;  // Zero until the driver selects a cut.
  uint64_t owner_ms;
  uint64_t state_bytes;
  uint64_t image_bytes;  // Encoded image before file framing. Zero if absent.
  uint64_t elapsed_ns;
  uint64_t encode_ns;
  uint64_t publish_ns;
} quorumkit_raft_snapshot_save;

#define QUORUMKIT_RAFT_SAVE_CAPACITY 16

typedef struct {
  size_t count;
  uint64_t dropped;  // Later attempts since the previous take. Stops at UINT64_MAX.
  quorumkit_raft_snapshot_save records[QUORUMKIT_RAFT_SAVE_CAPACITY];
} quorumkit_raft_snapshot_saves;

// Read the last attempt on this open even after STOPPED or overflow.
// EMPTY leaves out alone. Neither call advances the application cursor.
quorumkit_raft_peer_result quorumkit_raft_peer_latest_save(const quorumkit_raft_peer* peer,
                                                           quorumkit_raft_snapshot_save* out);

// Copy and clear the pending records and drop count on the opening thread.
// The latest save stays available. OK with count zero means no new work.
quorumkit_raft_peer_result quorumkit_raft_peer_take_saves(quorumkit_raft_peer* peer,
                                                          quorumkit_raft_snapshot_saves* out);

#define QUORUMKIT_RAFT_MAX_SNAPSHOT_BYTES (64u * 1024u * 1024u)

// Capture the application state through the last applied entry. Borrow
// up to 64 MiB for this call. Keep the same codec across all voters.
// BUSY means an outstanding capture ticket still owns the writer.
// On SNAPSHOT_TOO_LARGE report state.size and the limit above. The
// previous image and log stay in place and the voter can still serve.
quorumkit_raft_peer_result quorumkit_raft_peer_snapshot(quorumkit_raft_peer* peer, uint64_t now_ms,
                                                        quorumkit_raft_bytes state);

#ifdef __cplusplus
}
#endif

#endif
