// Can two voters stage their next images on the same volume? Reserve
// space before encoding and keep the ticket until the last worker exits.
#ifndef QUORUMKIT_RAFT_CAPTURE_H
#define QUORUMKIT_RAFT_CAPTURE_H

#include "quorumkit/raft/peer.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct quorumkit_raft_capture_pool quorumkit_raft_capture_pool;
typedef struct quorumkit_raft_capture_ticket quorumkit_raft_capture_ticket;

// One process allowance for a single volume. The host accounts for
// other processes and provides a shared monotone clock in milliseconds.
// No pacing when both rate fields are zero. Otherwise the burst must
// cover a whole stage. A cancellation never refunds the rate debit.
typedef struct {
  uint32_t jobs;  // 1 to 4096
  uint64_t memory_bytes;
  uint64_t staging_bytes;
  uint64_t reserve_bytes;  // Leave for required Raft writes and recovery.
  uint64_t bytes_per_second;
  uint64_t burst_bytes;
} quorumkit_raft_capture_limits;

// The host must enforce the declared encoder ceiling and include all
// state, scratch and language buffers in host_bytes. The native writer
// charges two image records and rounds the framed file up to block_bytes.
typedef struct {
  quorumkit_raft_snapshot_policy policy;
  uint8_t check;  // QUORUMKIT_RAFT_SNAPSHOT_*
  uint64_t max_state_bytes;
  uint64_t host_bytes;
  uint64_t growth_bytes;
  uint64_t block_bytes;
  uint64_t minimum;      // Inclusive cut in this group. Zero asks for a new cut.
  uint64_t deadline_ms;  // Expiration wins a tie before publication.
  bool has_free_bytes;
  uint64_t free_bytes;  // Current volume allowance before outstanding reservations.

  // For voters whose clocks start at open, sample the same instant on
  // the shared pool clock for pacing. By default now_ms serves both.
  bool has_pool_ms;
  uint64_t pool_ms;

  // Off by default. Let a follower finish installing this base and
  // replay its suffix before a routine entry or byte trigger moves it.
  bool has_grace;
  quorumkit_raft_snapshot_grace grace;
} quorumkit_raft_capture_request;

enum {
  QUORUMKIT_RAFT_CAPTURE_RESERVED = 1,
  QUORUMKIT_RAFT_CAPTURE_UNCHANGED,
  QUORUMKIT_RAFT_CAPTURE_WAIT,
  QUORUMKIT_RAFT_CAPTURE_MISSING_BYTES,
  QUORUMKIT_RAFT_CAPTURE_EXPIRED,
  QUORUMKIT_RAFT_CAPTURE_CONTENDED,
  QUORUMKIT_RAFT_CAPTURE_RUNNING,
  QUORUMKIT_RAFT_CAPTURE_FULL,
  QUORUMKIT_RAFT_CAPTURE_MEMORY,
  QUORUMKIT_RAFT_CAPTURE_STAGING,
  QUORUMKIT_RAFT_CAPTURE_UNKNOWN_SPACE,
  QUORUMKIT_RAFT_CAPTURE_RESERVE,
  QUORUMKIT_RAFT_CAPTURE_PACED,
  QUORUMKIT_RAFT_CAPTURE_CLOCK_LIMIT,
  QUORUMKIT_RAFT_CAPTURE_BEHIND,
  QUORUMKIT_RAFT_CAPTURE_BACKOFF,  // The previous private stage ran out of space.
  QUORUMKIT_RAFT_CAPTURE_REPLAY    // Let a follower finish with the current suffix.
};

typedef struct {
  uint8_t outcome;    // QUORUMKIT_RAFT_CAPTURE_*
  uint8_t trigger;    // For RESERVED, the QUORUMKIT_RAFT_PLAN_* reason.
  uint64_t index;     // Applied index for RESERVED, current base for UNCHANGED.
  uint64_t retry_ms;  // PACED uses the pool clock. Other alarms use voter time. Zero means no timer.
  quorumkit_raft_capture_ticket* ticket;  // Owned only on RESERVED.
} quorumkit_raft_capture_admission;

// Share a pool across owners. Close after all reserve calls return.
// Outstanding tickets keep their reservations after the pool closes.
quorumkit_raft_peer_result quorumkit_raft_capture_pool_open(const quorumkit_raft_capture_limits* limits,
                                                            quorumkit_raft_capture_pool** out);
void quorumkit_raft_capture_pool_close(quorumkit_raft_capture_pool* pool);

// Local to one open. Several callers can wait for the same target.
// A wait conveys no right to publish and owns no resources.
typedef struct {
  uint64_t instance;
  uint64_t target;  // Inclusive applied index selected on the first call.
} quorumkit_raft_capture_wait;

typedef struct {
  uint8_t place;                     // QUORUMKIT_RAFT_DEMAND_* from policy.h
  quorumkit_raft_log_position base;  // Current completed cut, zero before the first.
  uint64_t wanted;                   // Greatest pending minimum across callers. Zero means idle.
  quorumkit_raft_capture_wait wait;  // Present on READY, JOIN and DEFER.
} quorumkit_raft_capture_interest;

// Record a manual or backup request after draining the voter. Zero asks
// for the current applied index. BEHIND leaves a future request with
// the caller. COVERED means the current base already covers the target.
// On READY the host can try reserving through wanted. JOIN and DEFER
// leave the existing writer alone. No timer or encoder starts here.
quorumkit_raft_peer_result quorumkit_raft_peer_request_capture(quorumkit_raft_peer* peer, uint64_t now_ms,
                                                               uint64_t minimum, quorumkit_raft_capture_interest* out);

// Recheck the original target on the same open after an event or worker
// completion. Only COVERED establishes that the base has advanced far
// enough. A waiter can leave without canceling work for other callers.
// Both calls set out only on OK. A different open returns STALE.
quorumkit_raft_peer_result quorumkit_raft_peer_check_capture(quorumkit_raft_peer* peer, uint64_t now_ms,
                                                             quorumkit_raft_capture_wait wait,
                                                             quorumkit_raft_capture_interest* out);

// Call on the voter thread after draining the preceding event. Only OK
// sets out. Only RESERVED allows encoding. Freeze the selected state on
// this thread before letting the voter handle another event. On REPLAY,
// recheck on new log work, a follower reply or the returned deadline.
// A pressure or manual request bypasses this delay.
quorumkit_raft_peer_result quorumkit_raft_peer_reserve_capture(quorumkit_raft_peer* peer,
                                                               const quorumkit_raft_capture_pool* pool, uint64_t now_ms,
                                                               const quorumkit_raft_capture_request* request,
                                                               quorumkit_raft_capture_admission* out);

// Publish once on the same open after the host has checked the complete
// candidate. A newer applied prefix, an intervening cut or an expired
// ticket gives STALE. Only OK sets the durable cut. Drain after the call.
// On BUSY after an UNCHANGED save, release the buffers and ticket, then
// reserve again for the BACKOFF deadline. Sample space again at that tick.
// On STOPPED preserve the store and check the last save before close.
quorumkit_raft_peer_result quorumkit_raft_peer_publish_capture(quorumkit_raft_peer* peer, uint64_t now_ms,
                                                               quorumkit_raft_capture_ticket* ticket,
                                                               quorumkit_raft_bytes state,
                                                               quorumkit_raft_log_position* cut);

// Close once to return the slot and all byte credit, even after a
// failed publication. First join the encoder and free its buffers.
// Until close, a manual snapshot on this voter returns BUSY.
void quorumkit_raft_capture_ticket_close(quorumkit_raft_capture_ticket* ticket);

#ifdef __cplusplus
}
#endif

#endif
