// Freeze application state only after the whole stage fits.
#include "capture_lease.hpp"

#include <algorithm>

#include "../../instance.hpp"
#include "driver_access.hpp"
#include "endpoint.hpp"
#include "profile.hpp"
#include "quorumkit/raft/policy.h"

namespace quorumkit::raft::peer {

std::optional<Deferred> ReplayGrace::Check(TimeMs now, const CaptureRequest& request, const SnapshotPlan& plan,
                                           bool active) {
  const auto& log = plan.usage;
  const auto base = log.snapshot.index;
  if (!request.grace || !active || !base) return std::nullopt;

  const auto oldest = log.changes ? log.changes->oldest_ms : std::nullopt;
  const quorumkit_raft_snapshot_lag lag{.trigger = static_cast<uint8_t>(plan.action),
                                        .active = active,
                                        .first_ms = base == base_ ? first_ : now,
                                        .now_ms = now,
                                        .has_bytes = log.since_snapshot.bytes && log.waiting.bytes,
                                        .applied_bytes = log.since_snapshot.bytes.value_or(0),
                                        .waiting_bytes = log.waiting.bytes.value_or(0),
                                        .oldest_ms = oldest.value_or(0),
                                        .max_age_ms = oldest ? request.policy.max_age_ms.value_or(0) : 0};
  TimeMs alarm;
  if (!quorumkit_raft_snapshot_grace_until(&*request.grace, &lag, &alarm)) {
    return Deferred{Deferred::Reason::kInvalid};
  }
  if (!alarm) return std::nullopt;

  // A later request can shorten the original alarm. It can never buy
  // more time for this base, even if a different voter needs the suffix.
  if (base_ != base) {
    base_ = base;
    first_ = now;
    until_ = alarm;
  } else {
    until_ = std::min(until_, alarm);
  }
  if (now >= until_) return std::nullopt;
  return Deferred{Deferred::Reason::kReplay, until_};
}

void CaptureRetry::Full(uint64_t base, TimeMs now) noexcept {
  // Count consecutive failures above the same durable base. The cap on
  // the previous delay keeps doubling safe. Never wrap an owner tick.
  if (base != base_) delay_ = 0;
  base_ = base;
  delay_ = delay_ ? std::min<TimeMs>(30000, 2 * delay_) : 250;
  due_ = delay_ > UINT64_MAX - now ? std::nullopt : std::optional{now + delay_};
}

std::optional<Deferred> CaptureRetry::Check(uint64_t base, TimeMs now) const noexcept {
  if (!delay_ || base != base_) return std::nullopt;
  if (!due_) return Deferred{Deferred::Reason::kClockLimit};
  if (now < *due_) return Deferred{Deferred::Reason::kBackoff, due_};
  return std::nullopt;
}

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

std::error_code Endpoint::MergeCapture(TimeMs now, const LogUsage& usage, uint64_t minimum, CaptureInterest& out) {
  // The ticket may already be spent while the host still owns buffers.
  // A waiter can join only a live job for the same published prefix.
  uint64_t running = 0;
  if (const auto job = job_.lock(); job && !capture_.expired()) {
    if (now < job->started) return std::make_error_code(std::errc::invalid_argument);
    if (now < job->deadline && job->plan.usage.snapshot.index == usage.snapshot.index) {
      running = job->plan.usage.applied;
    }
  }

  const quorumkit_raft_snapshot_demand demand{usage.snapshot.index, usage.applied, running, wanted_};
  quorumkit_raft_snapshot_order order;
  if (!quorumkit_raft_merge_snapshot_request(&demand, minimum, &order)) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  out = {static_cast<CaptureInterest::Place>(order.place), usage.snapshot, minimum ? minimum : usage.applied,
         order.wanted};
  return {};
}

std::error_code Endpoint::RequestCapture(TimeMs now, uint64_t minimum, CaptureInterest& out) {
  if (Pending() || !updates_.empty()) return std::make_error_code(std::errc::operation_in_progress);
  if (Format().empty()) return std::make_error_code(std::errc::invalid_argument);

  SnapshotPlan plan;
  if (auto error = driver().PlanSnapshot(now, {}, SnapshotCheck::kManual, plan)) return error;
  if (auto error = MergeCapture(now, plan.usage, minimum, out)) return error;
  wanted_ = out.wanted;
  return {};
}

CaptureAdmission Endpoint::ReserveCapture(const CapturePool& pool, TimeMs now, const CaptureRequest& request) {
  using Reason = Deferred::Reason;
  if (Pending() || !updates_.empty()) return Deferred{Reason::kRunning};
  if (Format().empty()) return Deferred{Reason::kInvalid};
  const auto cost = request.profile.Cost();
  if (!cost || request.minimum >= INT64_MAX) return Deferred{Reason::kInvalid};
  if (request.grace && (!request.grace->max_delay_ms || !request.grace->max_log_bytes)) {
    return Deferred{Reason::kInvalid};
  }
  if (now >= request.deadline) return Deferred{Reason::kExpired};

  SnapshotPlan plan;
  const auto error = driver().PlanSnapshot(now, request.policy, request.check, plan);
  if (error == std::errc::invalid_argument) return Deferred{Reason::kInvalid};
  if (error == std::errc::operation_in_progress) return Deferred{Reason::kRunning};
  CheckDriver(error);

  // A routine visit below threshold adds no demand. A caller with a
  // minimum still needs to know whether the base already covers it.
  if (!plan.Due() && !request.minimum) return plan;
  CaptureInterest order;
  if (MergeCapture(now, plan.usage, request.minimum, order)) return Deferred{Reason::kInvalid};
  if (order.place == CaptureInterest::Place::kCovered) {
    wanted_ = order.wanted;
    plan.action = SnapshotPlan::Action::kUnchanged;
    plan.deadline_ms.reset();
    return plan;
  }
  if (order.place == CaptureInterest::Place::kBehind) return Deferred{Reason::kBehind};
  if (!plan.Due()) return plan;

  // Remember a threshold crossed while a worker owns the only slot.
  // Admission still needs a fresh check of time and space on the retry.
  if (!capture_.expired() || detail::DriverAccess::QueuedSnapshot(driver())) {
    wanted_ = order.wanted;
    return Deferred{Reason::kRunning};
  }
  if (auto wait = retry_.Check(order.base.index, now)) {
    wanted_ = order.wanted;
    return *wait;
  }
  // Check only due plans. A deferred capture owns no worker, rate or
  // memory credit. New log entries must trigger another byte check.
  if (request.grace) {
    if (auto wait = grace_.Check(now, request, plan, detail::DriverAccess::ReplayingSnapshot(driver()))) {
      if (wait->reason != Reason::kInvalid) wanted_ = order.wanted;
      return *wait;
    }
  }

  if (!capture_owner_) capture_owner_ = NewInstance();
  auto admission = pool.Try(capture_owner_, now, request.deadline, *cost, request.free_bytes, request.pool_ms);
  if (const auto* wait = std::get_if<Deferred>(&admission)) {
    if (wait->reason != Reason::kInvalid) wanted_ = order.wanted;
    return *wait;
  }

  CaptureLease lease(plan, now, request, std::get<CapturePool::Permit>(std::move(admission)));
  wanted_ = order.wanted;
  job_ = lease.job_;
  capture_ = lease.permit_;
  return lease;
}

std::error_code Endpoint::PublishCapture(TimeMs now, CaptureLease&& lease, std::string_view data) {
  // Consume the ticket even on refusal. Keep the permit through every
  // store operation, including unwinding from a failed publication.
  auto permit = std::move(lease.permit_);
  auto job = std::move(lease.job_);
  if (!permit || !job || capture_.lock() != permit || now < job->started) {
    return std::make_error_code(std::errc::invalid_argument);
  }
  if (now >= job->deadline) return std::make_error_code(std::errc::timed_out);
  if (data.size() > job->limit) return std::make_error_code(std::errc::message_size);
  if (Pending() || !updates_.empty()) return std::make_error_code(std::errc::operation_in_progress);

  // Synchronous capture can only save the current applied prefix. A
  // later update or another publication calls for a fresh sample.
  LogUsage current;
  if (auto ec = driver().GetLogUsage(current)) return ec;
  const auto& selected = job->plan.usage;
  if (current.applied != selected.applied || current.snapshot.index != selected.snapshot.index) {
    return std::make_error_code(std::errc::operation_canceled);
  }
  try {
    // The age alarm can fire while the worker encodes an entry-triggered
    // snapshot. Record the reason that actually started this job.
    return WriteSnapshot(now, data, job->plan.action);
  } catch (const ImageWriteError& failure) {
    // A failed directory sync can report the same ENOSPC after rename.
    // Keep that failure fatal. Never retry a required prefix edit here.
    if (!failure.unchanged || failure.error != std::errc::no_space_on_device) throw;
    retry_.Full(current.snapshot.index, now);
    return failure.error;
  }
}

}  // namespace quorumkit::raft::peer
