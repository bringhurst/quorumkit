// The archive missed three checks while one upload stalled. How many
// jobs should the owner start when the link comes back?
#pragma once

#include <cstdint>
#include <optional>
#include <random>
#include <string_view>

namespace quorumkit::backup {

// All times are monotonic milliseconds for one open owner. Never copy
// these timestamps into another process. The operator records UTC in
// the receipt. The caller fences the previous owner before reopening.
struct Timing {
  std::optional<uint64_t> interval_ms;
  uint64_t attempt_ms;
  uint64_t job_ms;
  uint64_t retry_ms;
  uint64_t max_retry_ms;
};

struct Attempt {
  uint64_t ticket;
  uint64_t minimum_index;  // Inclusive, in one enrolled source instance.
  uint64_t deadline_ms;
};

enum class Outcome { kVerified, kTransient, kStopped };

class Schedule {
 public:
  // Use the same instance and destination to spread checks across one
  // interval. Reconcile durable jobs before the first overdue check.
  Schedule(Timing timing, std::string_view instance, std::string_view destination, uint64_t now,
           uint64_t verified_index, bool overdue);
  Schedule(const Schedule&) = delete;
  Schedule& operator=(const Schedule&) = delete;

  // Observe the last applied index for capture-when-behind, or the last
  // published cut for a published-only schedule. Omit interval_ms to
  // accept only manual requests.
  void Observe(uint64_t now, uint64_t index);
  void Request(uint64_t minimum_index);
  std::optional<Attempt> Start(uint64_t now);

  // Expiry asks the owner to stop waiting. The attempt still owns its
  // resources until it has finished or been fenced and reconciled.
  bool Expired(uint64_t now);
  bool Finish(uint64_t now, uint64_t ticket, Outcome outcome, uint64_t verified_index = 0);

  uint64_t Covered() const { return covered_; }
  bool Pending() const { return pending_ || (job_ && !running_); }
  bool Stopped() const { return stopped_; }

 private:
  void Advance(uint64_t now);
  void Retry(uint64_t now);

  struct Job {
    uint64_t minimum_index;
    uint64_t end;
    uint64_t retry_at;
    uint64_t backoff;
  };

  Timing timing_;
  uint64_t now_;
  uint64_t covered_;
  std::optional<uint64_t> next_check_;
  std::optional<uint64_t> pending_;
  std::optional<Attempt> running_;
  std::optional<Job> job_;
  std::mt19937_64 jitter_;
  bool stopped_ = false;
};

}  // namespace quorumkit::backup
