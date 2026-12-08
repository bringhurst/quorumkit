#include "snapshot_throttle.hpp"

#include <butil/time.h>
#include <gflags/gflags.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <limits>
#include <memory>
#include <mutex>
#include <utility>

namespace braft {

DEFINE_bool(raft_enable_throttle_when_install_snapshot, true, "Rate limit snapshot file transfers");
DEFINE_int64(raft_minimal_throttle_threshold_mb, 0, "Minimum snapshot throughput in MiB per second");
DEFINE_int32(raft_max_install_snapshot_tasks_num, 1000, "Maximum concurrent follower snapshot downloads");

ThroughputSnapshotThrottle::ThroughputSnapshotThrottle(int64_t throttle_throughput_bytes, int64_t check_cycle)
    : _throttle_throughput_bytes(std::max<int64_t>(0, throttle_throughput_bytes)),
      _check_cycle(std::clamp<int64_t>(check_cycle, 1, 1000000)),
      _snapshot_task_num(0),
      _last_throughput_check_time_us(caculate_check_time_us(butil::cpuwide_time_us(), _check_cycle)),
      _cur_throughput_bytes(0) {}

ThroughputSnapshotThrottle::~ThroughputSnapshotThrottle() = default;

size_t ThroughputSnapshotThrottle::throttled_by_throughput(int64_t bytes) {
  constexpr int64_t mib = 1024 * 1024;
  const auto floor =
      std::clamp<int64_t>(FLAGS_raft_minimal_throttle_threshold_mb, 0, std::numeric_limits<int64_t>::max() / mib);
  const auto limit = std::max(_throttle_throughput_bytes, floor * mib) / _check_cycle;
  std::scoped_lock lock(_mutex);
  const auto cycle = caculate_check_time_us(butil::cpuwide_time_us(), _check_cycle);
  if (cycle != _last_throughput_check_time_us) {
    _last_throughput_check_time_us = cycle;
    _cur_throughput_bytes = 0;
  }

  const auto available = std::max<int64_t>(0, limit - _cur_throughput_bytes);
  const auto reserved = std::clamp<int64_t>(bytes, 0, available);
  _cur_throughput_bytes += reserved;
  return static_cast<size_t>(reserved);
}

bool ThroughputSnapshotThrottle::add_one_more_task(bool is_leader) {
  if (is_leader) {
    return true;
  }

  std::scoped_lock lock(_mutex);
  if (_snapshot_task_num >= FLAGS_raft_max_install_snapshot_tasks_num) {
    return false;
  }

  ++_snapshot_task_num;
  return true;
}

void ThroughputSnapshotThrottle::finish_one_task(bool is_leader) {
  if (is_leader) {
    return;
  }

  std::scoped_lock lock(_mutex);
  if (_snapshot_task_num > 0) {
    --_snapshot_task_num;
  }
}

void ThroughputSnapshotThrottle::return_unused_throughput(int64_t acquired, int64_t consumed, int64_t elapsed_us) {
  if (consumed < 0 || consumed >= acquired || elapsed_us < 0) {
    return;
  }

  std::scoped_lock lock(_mutex);
  if (elapsed_us <= butil::cpuwide_time_us() - _last_throughput_check_time_us) {
    _cur_throughput_bytes -= std::min(_cur_throughput_bytes, acquired - consumed);
  }
}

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

std::shared_ptr<const SnapshotRateLimit> MakeSnapshotRateLimit(
    const scoped_refptr<::braft::SnapshotThrottle>& throttle) {
  if (!throttle || !::braft::FLAGS_raft_enable_throttle_when_install_snapshot) {
    return {};
  }

  return std::make_shared<const SnapshotRateLimit>(SnapshotRateLimit{
      .reserve = [throttle](std::size_t bytes) { return throttle->throttled_by_throughput(bytes); },
      .return_unused =
          [throttle](std::size_t reserved, std::size_t used, std::chrono::microseconds elapsed) {
            throttle->return_unused_throughput(reserved, used, elapsed.count());
          },
      .retry_delay = [throttle] { return std::chrono::milliseconds(throttle->get_retry_interval_ms()); }});
}

void SetSnapshotThrottle(const scoped_refptr<::braft::SnapshotThrottle>& throttle, LiveReplica::Options& options) {
  if (!throttle) {
    return;
  }

  options.admit_snapshot = [throttle](auto direction) -> std::shared_ptr<const void> {
    auto slot = std::make_shared<SnapshotSlot>(throttle, direction == LiveReplica::SnapshotDirection::kSend);
    return slot->Admitted() ? std::move(slot) : nullptr;
  };
  if (auto rate = MakeSnapshotRateLimit(throttle)) {
    options.snapshot_read_limit = rate;
    options.download.rate_limit = std::move(rate);
  }
}

}  // namespace quorumkit::braft::legacy
