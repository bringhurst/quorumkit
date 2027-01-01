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

static void Grace(void) {
  quorumkit_raft_snapshot_grace limits = {10, 100};
  quorumkit_raft_snapshot_lag lag = {.active = true, .first_ms = 30, .has_bytes = true, .applied_bytes = 52};
  uint64_t until = 0;

  // A second peer starts at 39. It still has to finish by 40. An older
  // fee reaches its age limit at 36 and can shorten that allowance.
  for (uint8_t trigger = QUORUMKIT_RAFT_PLAN_MANUAL; trigger <= QUORUMKIT_RAFT_PLAN_BYTES; ++trigger) {
    lag.trigger = trigger;
    const bool routine = trigger == QUORUMKIT_RAFT_PLAN_ENTRIES || trigger == QUORUMKIT_RAFT_PLAN_BYTES;
    for (lag.now_ms = 30; lag.now_ms <= 41; ++lag.now_ms) {
      for (lag.waiting_bytes = 47; lag.waiting_bytes <= 49; ++lag.waiting_bytes) {
        for (unsigned age = 0; age < 2; ++age) {
          lag.oldest_ms = 20;
          lag.max_age_ms = age ? 16 : 0;
          const uint64_t stop = age ? 36 : 40;
          const bool wait = routine && lag.waiting_bytes < 48 && lag.now_ms < stop;
          assert(quorumkit_raft_snapshot_grace_until(&limits, &lag, &until));
          assert(until == (wait ? stop : 0));
        }
      }
    }
  }

  lag = (quorumkit_raft_snapshot_lag){.trigger = QUORUMKIT_RAFT_PLAN_BYTES, .active = true};
  assert(quorumkit_raft_snapshot_grace_until(&limits, &lag, &until) && until == 0);
  lag.has_bytes = true;
  lag.active = false;
  assert(quorumkit_raft_snapshot_grace_until(&limits, &lag, &until) && until == 0);
  lag.active = true;
  assert(quorumkit_raft_snapshot_grace_until(&limits, &lag, &until) && until == 10);

  // Neither a byte sum nor an alarm can wrap to a plausible small value.
  lag.applied_bytes = UINT64_MAX;
  lag.waiting_bytes = 1;
  assert(quorumkit_raft_snapshot_grace_until(&limits, &lag, &until) && until == 0);
  lag.applied_bytes = 1;
  lag.first_ms = lag.now_ms = UINT64_MAX - 9;
  assert(quorumkit_raft_snapshot_grace_until(&limits, &lag, &until) && until == 0);
  lag.oldest_ms = lag.first_ms;
  lag.max_age_ms = 9;
  assert(quorumkit_raft_snapshot_grace_until(&limits, &lag, &until) && until == UINT64_MAX);

  assert(!quorumkit_raft_snapshot_grace_until(NULL, &lag, &until));
  assert(!quorumkit_raft_snapshot_grace_until(&limits, NULL, &until));
  assert(!quorumkit_raft_snapshot_grace_until(&limits, &lag, NULL));
  ++lag.oldest_ms;
  assert(!quorumkit_raft_snapshot_grace_until(&limits, &lag, &until));
  lag.max_age_ms = 0;
  ++lag.first_ms;
  assert(!quorumkit_raft_snapshot_grace_until(&limits, &lag, &until));
  --lag.first_ms;
  lag.trigger = QUORUMKIT_RAFT_PLAN_WAIT;
  assert(!quorumkit_raft_snapshot_grace_until(&limits, &lag, &until));
  lag.trigger = QUORUMKIT_RAFT_PLAN_ENTRIES;
  limits.max_delay_ms = 0;
  assert(!quorumkit_raft_snapshot_grace_until(&limits, &lag, &until));
  limits = (quorumkit_raft_snapshot_grace){10, 0};
  assert(!quorumkit_raft_snapshot_grace_until(&limits, &lag, &until));
  assert(until == UINT64_MAX);
}

// Compare the one-index queue with the individual requests. Every
// subset of the first six applied entries can still be waiting.
static void Orders(void) {
  typedef quorumkit_raft_snapshot_demand Demand;
  typedef quorumkit_raft_snapshot_order Order;
  for (uint64_t base = 0; base <= 6; ++base) {
    for (uint64_t worker = 0; worker <= 6; ++worker) {
      for (unsigned mask = 0; mask < 64; ++mask) {
        Demand work = {base, 6, worker, 0};
        for (unsigned i = 1; i <= 6; ++i) {
          if (mask & (1u << (i - 1))) work.wanted = i;
        }
        for (unsigned minimum = 0; minimum <= 7; ++minimum) {
          Order order;
          assert(quorumkit_raft_merge_snapshot_request(&work, minimum, &order));
          const unsigned target = minimum ? minimum : 6;
          unsigned need = 0;
          for (unsigned i = 1; i <= 6; ++i) {
            if (i > base && (i == target || (mask & (1u << (i - 1))))) need = i;
          }
          assert(order.wanted == need);

          if (target == 7) {
            assert(order.place == QUORUMKIT_RAFT_DEMAND_BEHIND);
          } else if (target <= base) {
            assert(order.place == QUORUMKIT_RAFT_DEMAND_COVERED);
          } else if (!worker) {
            assert(order.place == QUORUMKIT_RAFT_DEMAND_READY);
          } else if (worker == 6) {
            assert(order.place == QUORUMKIT_RAFT_DEMAND_JOIN);
          } else {
            assert(order.place == QUORUMKIT_RAFT_DEMAND_DEFER);
          }
        }
      }
    }
  }

  Demand last = {0, INT64_MAX - 1, 0, 0};
  Order out;
  assert(quorumkit_raft_merge_snapshot_request(&last, 0, &out));
  assert(out.place == QUORUMKIT_RAFT_DEMAND_READY && out.wanted == INT64_MAX - 1);
  assert(!quorumkit_raft_merge_snapshot_request(NULL, 1, &out));
  assert(!quorumkit_raft_merge_snapshot_request(&last, 1, NULL));
  assert(!quorumkit_raft_merge_snapshot_request(&last, INT64_MAX, &out));
  const Demand invalid[] = {{4, 3, 0, 0}, {1, 2, 3, 0}, {1, 2, 0, 3}, {0, INT64_MAX, 0, 0}};
  for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
    assert(!quorumkit_raft_merge_snapshot_request(&invalid[i], 1, &out));
  }
  assert(out.place == QUORUMKIT_RAFT_DEMAND_READY && out.wanted == INT64_MAX - 1);
}

int main(void) {
  Limits();
  Boundaries();
  Grace();
  Orders();
  return 0;
}
