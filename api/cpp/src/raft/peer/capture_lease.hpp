// Can a slow encoder still publish its book? Keep the credit until the
// writer drops its ticket. Check the open voter and the cut on return.
#pragma once

#include "capture_pool.hpp"
#include "quorumkit/raft/policy.h"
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
  std::optional<quorumkit_raft_snapshot_grace> grace{};
};

// One target per caller. The owner remembers only the greatest target
// until a complete image and prefix edit cover it.
struct CaptureInterest {
  enum class Place : uint8_t {
    kBehind = QUORUMKIT_RAFT_DEMAND_BEHIND,
    kCovered = QUORUMKIT_RAFT_DEMAND_COVERED,
    kJoin = QUORUMKIT_RAFT_DEMAND_JOIN,
    kDefer = QUORUMKIT_RAFT_DEMAND_DEFER,
    kReady = QUORUMKIT_RAFT_DEMAND_READY,
  };
  Place place;
  LogPosition base;  // Actual durable cut, including on a deferral.
  uint64_t target;   // Keep this minimum on the same open when checking again.
  uint64_t wanted;   // Greatest outstanding minimum. Zero means idle.
};

// Each published base gets one allowance, shared by all lagging peers.
// Switching pools or renewing the space reading cannot renew the clock.
class ReplayGrace {
 public:
  std::optional<Deferred> Check(TimeMs now, const CaptureRequest& request, const SnapshotPlan& plan, bool active);

 private:
  uint64_t base_ = 0;
  TimeMs first_ = 0;
  TimeMs until_ = 0;
};

// A stale volume reading can admit a stage that runs out of space.
// Delay only optional work on this open. A new base clears the debt.
class CaptureRetry {
 public:
  void Full(uint64_t base, TimeMs now) noexcept;
  std::optional<Deferred> Check(uint64_t base, TimeMs now) const noexcept;

 private:
  uint64_t base_ = 0;
  TimeMs delay_ = 0;
  std::optional<TimeMs> due_;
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

  const SnapshotPlan& Plan() const { return job_->plan; }
  uint64_t Limit() const { return job_->limit; }
  TimeMs Deadline() const { return job_->deadline; }

  // A host can own the input longer than the right to publish it.
  // Keep this reference with the buffers until the last one is gone.
  std::shared_ptr<const CapturePool::Permit> KeepCredit() const { return permit_; }

 private:
  friend class Endpoint;
  struct Job {
    SnapshotPlan plan;
    uint64_t limit;
    TimeMs started;
    TimeMs deadline;
  };

  CaptureLease(SnapshotPlan plan, TimeMs now, const CaptureRequest& request, CapturePool::Permit permit)
      : job_(std::make_shared<const Job>(Job{std::move(plan), request.profile.max_state_bytes, now, request.deadline})),
        permit_(std::make_shared<CapturePool::Permit>(std::move(permit))) {}

  // Spending the job ends joins. The worker can still hold memory credit
  // until it frees the last buffer, including on a different thread.
  std::shared_ptr<const Job> job_;
  std::shared_ptr<CapturePool::Permit> permit_;
};

// A plan alone means wait or use the existing image. Only a lease
// authorizes the host to freeze and encode a new candidate.
using CaptureAdmission = std::variant<SnapshotPlan, Deferred, CaptureLease>;

}  // namespace quorumkit::raft::peer
