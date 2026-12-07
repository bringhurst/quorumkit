#include "snapshot_throttle.hpp"

#include <gflags/gflags.h>

#include <chrono>
#include <cstddef>
#include <memory>
#include <utility>

namespace braft {

DEFINE_bool(raft_enable_throttle_when_install_snapshot, true, "Rate limit snapshot file transfers");

}  // namespace braft

namespace quorumkit::braft::legacy {
namespace {

class SnapshotSlot final {
 public:
  SnapshotSlot(const scoped_refptr<::braft::SnapshotThrottle>& throttle, bool sending)
      : throttle_(throttle), sending_(sending), admitted_(throttle_->add_one_more_task(sending_)) {}

  ~SnapshotSlot() {
    if (admitted_) {
      throttle_->finish_one_task(sending_);
    }
  }

  [[nodiscard]] bool Admitted() const { return admitted_; }

 private:
  scoped_refptr<::braft::SnapshotThrottle> throttle_;
  bool sending_;
  bool admitted_;
};

}  // namespace

void SetSnapshotThrottle(const scoped_refptr<::braft::SnapshotThrottle>& throttle, LiveReplica::Options& options) {
  if (!throttle) {
    return;
  }

  options.admit_snapshot = [throttle](auto direction) -> std::shared_ptr<const void> {
    auto slot = std::make_shared<SnapshotSlot>(throttle, direction == LiveReplica::SnapshotDirection::kSend);
    return slot->Admitted() ? std::move(slot) : nullptr;
  };
  if (::braft::FLAGS_raft_enable_throttle_when_install_snapshot) {
    auto rate = std::make_shared<const SnapshotRateLimit>(SnapshotRateLimit{
        .reserve = [throttle](std::size_t bytes) { return throttle->throttled_by_throughput(bytes); },
        .return_unused =
            [throttle](std::size_t reserved, std::size_t used, std::chrono::microseconds elapsed) {
              throttle->return_unused_throughput(reserved, used, elapsed.count());
            },
        .retry_delay = [throttle] { return std::chrono::milliseconds(throttle->get_retry_interval_ms()); }});
    options.snapshot_read_limit = rate;
    options.download.rate_limit = std::move(rate);
  }
}

}  // namespace quorumkit::braft::legacy
