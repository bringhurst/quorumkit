// One four-byte fee and an opening no-op cost 52 bytes in the file log.
// Can the count, byte or age limit ask for a snapshot first?
#include "quorumkit/raft/policy.h"

#include <assert.h>
#include <stddef.h>

typedef quorumkit_raft_snapshot_sample Sample;
typedef quorumkit_raft_snapshot_policy Policy;
typedef quorumkit_raft_snapshot_plan Plan;

static void Check(Policy limits, Sample sample, uint8_t request, uint8_t action, uint64_t deadline) {
  Plan result = {255, 123};
  assert(quorumkit_raft_plan_snapshot(&limits, &sample, request, &result));
  assert(result.action == action && result.deadline_ms == deadline);
}

static void Refuse(Policy limits, Sample sample, uint8_t request) {
  Plan result = {255, 123};
  assert(!quorumkit_raft_plan_snapshot(&limits, &sample, request, &result));
  assert(result.action == 255 && result.deadline_ms == 123);
}

static const Sample fees = {2, 4, true, 52, QUORUMKIT_RAFT_CHANGE_TIMED, 30, 39};
static const Policy policy = {{true, 2}, {true, 52}, {true, 10}, 3};

static void Limits(void) {
  const uint8_t routine = QUORUMKIT_RAFT_SNAPSHOT_ROUTINE;
  const Policy off = {.min_gap = 1};
  Check(off, fees, routine, QUORUMKIT_RAFT_PLAN_WAIT, 0);
  Check(off, fees, QUORUMKIT_RAFT_SNAPSHOT_MANUAL, QUORUMKIT_RAFT_PLAN_MANUAL, 0);
  Check(policy, fees, routine, QUORUMKIT_RAFT_PLAN_WAIT, 40);
  Check(policy, fees, QUORUMKIT_RAFT_SNAPSHOT_PRESSURE, QUORUMKIT_RAFT_PLAN_PRESSURE, 0);

  Sample sample = fees;
  sample.now_ms = 40;
  Check(policy, sample, routine, QUORUMKIT_RAFT_PLAN_AGE, 0);
  sample.change = QUORUMKIT_RAFT_CHANGE_RECOVERED;
  Check(policy, sample, routine, QUORUMKIT_RAFT_PLAN_RECOVERED, 0);
  sample.change = QUORUMKIT_RAFT_CHANGE_QUIET;
  Check(policy, sample, routine, QUORUMKIT_RAFT_PLAN_WAIT, 0);
  sample.base = sample.applied;
  sample.bytes = 0;
  for (uint8_t request = 0; request < 3; ++request) {
    Check(policy, sample, request, QUORUMKIT_RAFT_PLAN_UNCHANGED, 0);
  }

  // Every combination of enabled thresholds. A missing byte count can
  // leave an age timer running. It cannot hide a known entry trigger.
  for (unsigned mask = 0; mask < 8; ++mask) {
    Policy rule = policy;
    rule.max_log_entries.enabled = (mask & 1) != 0;
    rule.max_log_bytes.enabled = (mask & 2) != 0;
    rule.max_age_ms.enabled = (mask & 4) != 0;
    rule.min_gap = 2;
    for (unsigned i = 0; i < 3; ++i) {
      sample = fees;
      sample.has_bytes = i != 0;
      sample.bytes = i == 1 ? 0 : 52;
      const uint64_t due = (mask & 4) ? 40 : 0;
      if (mask & 1) {
        Check(rule, sample, routine, QUORUMKIT_RAFT_PLAN_ENTRIES, 0);
      } else if ((mask & 2) && i == 2) {
        Check(rule, sample, routine, QUORUMKIT_RAFT_PLAN_BYTES, 0);
      } else if ((mask & 2) && !sample.has_bytes) {
        Check(rule, sample, routine, QUORUMKIT_RAFT_PLAN_MISSING_BYTES, due);
      } else {
        Check(rule, sample, routine, QUORUMKIT_RAFT_PLAN_WAIT, due);
      }
    }
  }
}

static void Boundaries(void) {
  Policy limits = policy;
  Sample sample = fees;
  sample.oldest_ms = UINT64_MAX - 10;
  sample.now_ms = UINT64_MAX - 1;
  Check(limits, sample, 0, QUORUMKIT_RAFT_PLAN_WAIT, UINT64_MAX);
  sample.now_ms = UINT64_MAX;
  Check(limits, sample, 0, QUORUMKIT_RAFT_PLAN_AGE, 0);
  ++sample.oldest_ms;
  Check(limits, sample, 0, QUORUMKIT_RAFT_PLAN_CLOCK_LIMIT, 0);

  sample = fees;
  sample.applied = INT64_MAX - 1;
  Check(limits, sample, 0, QUORUMKIT_RAFT_PLAN_ENTRIES, 0);
  ++sample.applied;
  Refuse(limits, sample, QUORUMKIT_RAFT_SNAPSHOT_PRESSURE);
  sample = fees;
  sample.base = sample.applied + 1;
  Refuse(limits, sample, 0);
  sample = fees;
  sample.oldest_ms = sample.now_ms + 1;
  Refuse(limits, sample, 0);
  sample.change = 3;
  Refuse(limits, sample, 0);
  Refuse(limits, fees, 3);
  limits.min_gap = 0;
  Refuse(limits, fees, 0);
  limits = policy;
  limits.max_age_ms.value = 0;
  Refuse(limits, fees, 0);

  Plan out = {255, 123};
  assert(!quorumkit_raft_plan_snapshot(NULL, &fees, 0, &out));
  assert(!quorumkit_raft_plan_snapshot(&policy, NULL, 0, &out));
  assert(!quorumkit_raft_plan_snapshot(&policy, &fees, 0, NULL));
  assert(out.action == 255 && out.deadline_ms == 123);
}

int main(void) {
  Limits();
  Boundaries();
  return 0;
}
