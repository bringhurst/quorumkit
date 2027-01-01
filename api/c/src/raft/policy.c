// Pass a single applied-prefix sample to the local scheduling rule.
#include "quorumkit/raft/policy.h"

#include <lean/lean.h>

#include "quorumkit/runtime.h"

lean_obj_res quorumkit_lean_snapshot_plan(uint64_t entries, uint64_t bytes, uint64_t age, uint64_t gap, uint64_t base,
                                          uint64_t applied, uint64_t size, uint64_t oldest, uint64_t now,
                                          uint8_t by_count, uint8_t by_size, uint8_t by_age, uint8_t known,
                                          uint8_t change, uint8_t request);
uint8_t quorumkit_lean_snapshot_action(lean_obj_arg result);
uint64_t quorumkit_lean_snapshot_deadline(lean_obj_arg result);

bool quorumkit_raft_plan_snapshot(const quorumkit_raft_snapshot_policy* policy,
                                  const quorumkit_raft_snapshot_sample* sample, uint8_t request,
                                  quorumkit_raft_snapshot_plan* out) {
  if (!policy || !sample || !out || !quorumkit_initialize()) return false;

  const quorumkit_raft_snapshot_threshold entries = policy->max_log_entries;
  const quorumkit_raft_snapshot_threshold bytes = policy->max_log_bytes;
  const quorumkit_raft_snapshot_threshold age = policy->max_age_ms;
  lean_object* result = quorumkit_lean_snapshot_plan(
      entries.enabled ? entries.value : 0, bytes.enabled ? bytes.value : 0, age.enabled ? age.value : 0,
      policy->min_gap, sample->base, sample->applied, sample->has_bytes ? sample->bytes : 0,
      sample->change == QUORUMKIT_RAFT_CHANGE_TIMED ? sample->oldest_ms : 0, sample->now_ms, entries.enabled,
      bytes.enabled, age.enabled, sample->has_bytes, sample->change, request);

  // Each projection consumes one reference to the same decision.
  lean_inc(result);
  const uint8_t action = quorumkit_lean_snapshot_action(result);
  const uint64_t deadline = quorumkit_lean_snapshot_deadline(result);
  if (!action) return false;

  *out = (quorumkit_raft_snapshot_plan){action, deadline};
  return true;
}
