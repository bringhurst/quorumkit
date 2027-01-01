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

#ifdef __cplusplus
}
#endif

#endif
