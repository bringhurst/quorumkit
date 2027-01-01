// Which local snapshot request is due? Compare applied work above one
// published cut. The host owns the clock, space reservation and writer.
#ifndef QUORUMKIT_RAFT_POLICY_H
#define QUORUMKIT_RAFT_POLICY_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
  bool enabled;
  uint64_t value;  // Positive when enabled. Ignored otherwise.
} quorumkit_raft_snapshot_threshold;

typedef struct {
  quorumkit_raft_snapshot_threshold max_log_entries;
  quorumkit_raft_snapshot_threshold max_log_bytes;
  quorumkit_raft_snapshot_threshold max_age_ms;
  uint64_t min_gap;  // Positive applied entries for a count or byte trigger.
} quorumkit_raft_snapshot_policy;

enum {
  QUORUMKIT_RAFT_CHANGE_QUIET,
  QUORUMKIT_RAFT_CHANGE_RECOVERED,  // Old applied work with no trustworthy age.
  QUORUMKIT_RAFT_CHANGE_TIMED
};

// Both indexes include their entries. Count encoded bytes strictly above
// base through applied. A configuration change starts the age clock. A
// no-op counts as an entry and leaves that clock alone.
typedef struct {
  uint64_t base;
  uint64_t applied;
  bool has_bytes;
  uint64_t bytes;
  uint8_t change;      // QUORUMKIT_RAFT_CHANGE_*
  uint64_t oldest_ms;  // First pending change on this clock, only for TIMED.
  uint64_t now_ms;
} quorumkit_raft_snapshot_sample;

enum { QUORUMKIT_RAFT_SNAPSHOT_ROUTINE, QUORUMKIT_RAFT_SNAPSHOT_MANUAL, QUORUMKIT_RAFT_SNAPSHOT_PRESSURE };

enum {
  QUORUMKIT_RAFT_PLAN_UNCHANGED = 1,
  QUORUMKIT_RAFT_PLAN_CLOCK_LIMIT,
  QUORUMKIT_RAFT_PLAN_WAIT,
  QUORUMKIT_RAFT_PLAN_MISSING_BYTES,
  QUORUMKIT_RAFT_PLAN_MANUAL,
  QUORUMKIT_RAFT_PLAN_PRESSURE,
  QUORUMKIT_RAFT_PLAN_RECOVERED,
  QUORUMKIT_RAFT_PLAN_AGE,
  QUORUMKIT_RAFT_PLAN_ENTRIES,
  QUORUMKIT_RAFT_PLAN_BYTES
};

typedef struct {
  uint8_t action;        // QUORUMKIT_RAFT_PLAN_*
  uint64_t deadline_ms;  // Next check for WAIT or MISSING_BYTES. Zero means no timer.
} quorumkit_raft_snapshot_plan;

// Pure scheduling query. Pass one QUORUMKIT_RAFT_SNAPSHOT_* request.
// MANUAL through BYTES ask for a capture at sample.applied. Finish the
// application's effects and reserve space before freezing that state.
// Only successful publication and the log edit can move the actual cut.
// False leaves out untouched on invalid input or an unavailable runtime.
bool quorumkit_raft_plan_snapshot(const quorumkit_raft_snapshot_policy* policy,
                                  const quorumkit_raft_snapshot_sample* sample, uint8_t request,
                                  quorumkit_raft_snapshot_plan* out);

// How long can a leader leave its current suffix available to a peer
// installing the base or replaying entries after it? Both limits must
// be positive. Reaching either one ends the delay.
typedef struct {
  uint64_t max_delay_ms;
  uint64_t max_log_bytes;  // Applied and waiting bytes above this base.
} quorumkit_raft_snapshot_grace;

typedef struct {
  uint8_t trigger;    // Due plan action, MANUAL through BYTES.
  bool active;        // A follower still needs the suffix after this image.
  uint64_t first_ms;  // First deferral on this open and base, or now_ms on the first check.
  uint64_t now_ms;
  bool has_bytes;  // Both encoded lengths are known.
  uint64_t applied_bytes;
  uint64_t waiting_bytes;
  uint64_t oldest_ms;   // Oldest change on this open when max_age_ms is positive.
  uint64_t max_age_ms;  // Zero for no age alarm, including a quiet log.
} quorumkit_raft_snapshot_lag;

// Check one due plan. A positive output is the next check on the voter
// clock. Zero releases the hold. The host must still check writer credit.
// False leaves the output unchanged. This call never starts a timer.
bool quorumkit_raft_snapshot_grace_until(const quorumkit_raft_snapshot_grace* limits,
                                         const quorumkit_raft_snapshot_lag* lag, uint64_t* until_ms);

// One open voter after application drains. Each index includes its
// entry. Pass zero for a missing cut or an idle writer. Keep wanted
// even while a job is running. Only a completed cut can clear it.
typedef struct {
  uint64_t base;
  uint64_t applied;
  uint64_t running;  // Frozen index until the worker releases its slot.
  uint64_t wanted;   // Greatest requested index still waiting for a save.
} quorumkit_raft_snapshot_demand;

enum {
  QUORUMKIT_RAFT_DEMAND_BEHIND = 1,  // Retry when the target applies.
  QUORUMKIT_RAFT_DEMAND_COVERED,     // The current base covers this request.
  QUORUMKIT_RAFT_DEMAND_JOIN,        // Wait for the job at the current prefix.
  QUORUMKIT_RAFT_DEMAND_DEFER,       // An old worker still owns its slot.
  QUORUMKIT_RAFT_DEMAND_READY        // Try to reserve a new capture.
};

typedef struct {
  uint8_t place;    // QUORUMKIT_RAFT_DEMAND_*
  uint64_t wanted;  // Carry this index to the next check. Zero means idle.
} quorumkit_raft_snapshot_order;

// Combine a due plan or a manual request with earlier work. Zero minimum
// asks for the current applied index. Save that target with the caller.
// Recheck against the actual published base before returning success.
// This call starts no work. False leaves out unchanged on invalid input.
bool quorumkit_raft_merge_snapshot_request(const quorumkit_raft_snapshot_demand* demand, uint64_t minimum,
                                           quorumkit_raft_snapshot_order* out);

#ifdef __cplusplus
}
#endif

#endif
