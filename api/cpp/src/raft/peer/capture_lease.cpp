// Freeze application state only after the whole stage fits.
#include "capture_lease.hpp"

#include "../../instance.hpp"
#include "endpoint.hpp"
#include "profile.hpp"

namespace quorumkit::raft::peer {

std::optional<CaptureCost> CaptureProfile::Cost() const noexcept {
  if (max_state_bytes > kSnapshotState || host_bytes < max_state_bytes || !block_bytes) return std::nullopt;

  // Charge the largest legal group, format and joint roster even if the
  // previous image had just one voter. The file adds a four-byte count.
  const uint64_t image = kImage - kSnapshotState + max_state_bytes;
  const auto file = image + 4;
  const auto blocks = file / block_bytes + (file % block_bytes != 0);
  if (blocks > UINT64_MAX / block_bytes) return std::nullopt;
  const auto stage = blocks * block_bytes;

  // Budget a second native record during encoding or an in-memory
  // publication. Host bytes also cover the application input and scratch.
  if (host_bytes > UINT64_MAX - 2 * image || growth_bytes > UINT64_MAX - stage) return std::nullopt;
  return CaptureCost{host_bytes + 2 * image, stage, growth_bytes};
}

CaptureAdmission Endpoint::ReserveCapture(const CapturePool& pool, TimeMs now, const CaptureRequest& request) {
  using Reason = Deferred::Reason;
  if (Pending() || !updates_.empty()) return Deferred{Reason::kRunning};
  if (Format().empty()) return Deferred{Reason::kInvalid};
  const auto cost = request.profile.Cost();
  if (!cost || request.minimum >= INT64_MAX) return Deferred{Reason::kInvalid};
  if (now >= request.deadline) return Deferred{Reason::kExpired};

  SnapshotPlan plan;
  const auto error = driver().PlanSnapshot(now, request.policy, request.check, plan);
  if (error == std::errc::invalid_argument) return Deferred{Reason::kInvalid};
  if (error == std::errc::operation_in_progress) return Deferred{Reason::kRunning};
  CheckDriver(error);

  if (request.minimum && request.minimum <= plan.usage.snapshot.index) {
    plan.action = SnapshotPlan::Action::kUnchanged;
    plan.deadline_ms.reset();
    return plan;
  }
  if (request.minimum > plan.usage.applied) return Deferred{Reason::kBehind};
  if (!plan.Due()) return plan;

  // One voter can use only one pool at a time. A discarded job frees
  // its slot without reaching back into a possibly closed endpoint.
  if (!capture_.expired()) return Deferred{Reason::kRunning};
  if (!capture_owner_) capture_owner_ = NewInstance();
  auto admission = pool.Try(capture_owner_, now, request.deadline, *cost, request.free_bytes, request.pool_ms);
  if (const auto* wait = std::get_if<Deferred>(&admission)) return *wait;

  CaptureLease lease(plan, now, request, std::get<CapturePool::Permit>(std::move(admission)));
  capture_ = lease.permit_;
  return lease;
}

std::error_code Endpoint::PublishCapture(TimeMs now, CaptureLease&& lease, std::string_view data) {
  // Consume the ticket even on refusal. Keep the permit through every
  // store operation, including unwinding from a failed publication.
  auto permit = std::move(lease.permit_);
  if (!permit || capture_.lock() != permit || now < lease.started_) {
    return std::make_error_code(std::errc::invalid_argument);
  }
  if (now >= lease.Deadline()) return std::make_error_code(std::errc::timed_out);
  if (data.size() > lease.Limit()) return std::make_error_code(std::errc::message_size);
  if (Pending() || !updates_.empty()) return std::make_error_code(std::errc::operation_in_progress);

  // Synchronous capture can only save the current applied prefix. A
  // later update or another publication calls for a fresh sample.
  LogUsage current;
  if (auto ec = driver().GetLogUsage(current)) return ec;
  const auto& selected = lease.Plan().usage;
  if (current.applied != selected.applied || current.snapshot.index != selected.snapshot.index) {
    return std::make_error_code(std::errc::operation_canceled);
  }
  return WriteSnapshot(now, data);
}

}  // namespace quorumkit::raft::peer
