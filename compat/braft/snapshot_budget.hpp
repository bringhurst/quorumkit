#ifndef QUORUMKIT_BRAFT_SNAPSHOT_BUDGET_HPP
#define QUORUMKIT_BRAFT_SNAPSHOT_BUDGET_HPP

#include <algorithm>

#include "quorumkit/braft/snapshot_rate_limit.hpp"

namespace quorumkit::braft::detail {

class SnapshotBudget final {
 public:
  SnapshotBudget(const SnapshotRateLimit* limit, std::size_t requested)
      : limit_(limit && limit->reserve ? limit : nullptr),
        start_(limit_ ? Clock::now() : Clock::time_point{}),
        reserved_(limit_ ? limit_->reserve(requested) : requested),
        available_(std::min(requested, reserved_)) {}

  ~SnapshotBudget() {
    if (limit_ && limit_->return_unused && used_ < reserved_) {
      limit_->return_unused(reserved_, used_,
                            std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start_));
    }
  }

  SnapshotBudget(const SnapshotBudget&) = delete;
  SnapshotBudget& operator=(const SnapshotBudget&) = delete;

  [[nodiscard]] std::size_t Available() const { return available_; }
  void Consume(std::size_t bytes) { used_ = bytes; }

 private:
  using Clock = std::chrono::steady_clock;
  const SnapshotRateLimit* limit_;
  Clock::time_point start_;
  std::size_t reserved_;
  std::size_t available_;
  std::size_t used_ = 0;
};

}  // namespace quorumkit::braft::detail

#endif
