// Can a slow encoder still publish its book? Keep the credit until the
// writer drops its ticket. Check the open voter and the cut on return.
#pragma once

#include "capture_pool.hpp"
#include "quorumkit/raft/policy.hpp"

namespace quorumkit::raft::peer {

struct CaptureProfile {
  uint64_t max_state_bytes;
  uint64_t host_bytes;  // All encoder, frozen state and language bridge buffers.
  uint64_t growth_bytes;
  uint64_t block_bytes;  // Allocation unit of the stage volume.

  std::optional<CaptureCost> Cost() const noexcept;
};

struct CaptureRequest {
  SnapshotPolicy policy;
  SnapshotCheck check;
  CaptureProfile profile;
  uint64_t minimum;  // Inclusive. Zero requests the next eligible cut.
  TimeMs deadline;
  std::optional<uint64_t> free_bytes;
  std::optional<TimeMs> pool_ms{};  // Same instant on the shared rate clock.
};

class Endpoint;

// A lease can move to a worker with the frozen application bytes. Only
// the opening thread can publish them. Destruction cancels private work.
class CaptureLease final {
 public:
  CaptureLease(CaptureLease&&) noexcept = default;
  CaptureLease& operator=(CaptureLease&&) noexcept = default;
  CaptureLease(const CaptureLease&) = delete;
  CaptureLease& operator=(const CaptureLease&) = delete;

  const SnapshotPlan& Plan() const { return plan_; }
  uint64_t Limit() const { return limit_; }
  TimeMs Deadline() const { return deadline_; }

  // A host can own the input longer than the right to publish it.
  // Keep this reference with the buffers until the last one is gone.
  std::shared_ptr<const CapturePool::Permit> KeepCredit() const { return permit_; }

 private:
  friend class Endpoint;
  CaptureLease(SnapshotPlan plan, TimeMs now, const CaptureRequest& request, CapturePool::Permit permit)
      : plan_(std::move(plan)),
        limit_(request.profile.max_state_bytes),
        started_(now),
        deadline_(request.deadline),
        permit_(std::make_shared<CapturePool::Permit>(std::move(permit))) {}

  SnapshotPlan plan_;
  uint64_t limit_;
  TimeMs started_;
  TimeMs deadline_;
  std::shared_ptr<CapturePool::Permit> permit_;
};

// A plan alone means wait or use the existing image. Only a lease
// authorizes the host to freeze and encode a new candidate.
using CaptureAdmission = std::variant<SnapshotPlan, Deferred, CaptureLease>;

}  // namespace quorumkit::raft::peer
