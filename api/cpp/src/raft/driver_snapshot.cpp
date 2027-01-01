#include <utility>

#include "quorumkit/raft/driver.hpp"
#include "quorumkit/raft/policy.h"
#include "replica_state.hpp"

namespace quorumkit::raft {
namespace {

// The standalone driver header has no dependency on the C headers.
// Check the tags here at the boundary with the compiled rule.
using Action = SnapshotPlan::Action;
static_assert(static_cast<int>(SnapshotCheck::kRoutine) == QUORUMKIT_RAFT_SNAPSHOT_ROUTINE &&
              static_cast<int>(SnapshotCheck::kManual) == QUORUMKIT_RAFT_SNAPSHOT_MANUAL &&
              static_cast<int>(SnapshotCheck::kPressure) == QUORUMKIT_RAFT_SNAPSHOT_PRESSURE);
static_assert(static_cast<int>(Action::kUnchanged) == QUORUMKIT_RAFT_PLAN_UNCHANGED &&
              static_cast<int>(Action::kClockLimit) == QUORUMKIT_RAFT_PLAN_CLOCK_LIMIT &&
              static_cast<int>(Action::kWait) == QUORUMKIT_RAFT_PLAN_WAIT &&
              static_cast<int>(Action::kMissingBytes) == QUORUMKIT_RAFT_PLAN_MISSING_BYTES &&
              static_cast<int>(Action::kManual) == QUORUMKIT_RAFT_PLAN_MANUAL &&
              static_cast<int>(Action::kPressure) == QUORUMKIT_RAFT_PLAN_PRESSURE &&
              static_cast<int>(Action::kRecovered) == QUORUMKIT_RAFT_PLAN_RECOVERED &&
              static_cast<int>(Action::kAge) == QUORUMKIT_RAFT_PLAN_AGE &&
              static_cast<int>(Action::kEntries) == QUORUMKIT_RAFT_PLAN_ENTRIES &&
              static_cast<int>(Action::kBytes) == QUORUMKIT_RAFT_PLAN_BYTES);

}  // namespace

std::error_code Driver::BeginSnapshotInstall(TimeMs now, protocol::SnapshotRequest request,
                                             const std::function<std::error_code()>& prepare,
                                             SnapshotAdmission& admission) {
  Status before;
  if (auto ec = BeginEvent(now, before)) {
    return ec;
  }

  detail::ReplicaState::SnapshotAdmission result;
  const auto ec = replica_->ReceiveSnapshot(std::move(request), prepare, result);
  if (result.contact) {
    vote_wait_started_ = now;
  }

  if (auto error = EndEvent(before, ec, result.contact)) {
    return error;
  }

  admission = result.download_id ? SnapshotAdmission(*result.download_id) : SnapshotAdmission(result.reply);
  return {};
}

std::error_code Driver::PlanSnapshot(TimeMs now, const SnapshotPolicy& policy, SnapshotCheck request,
                                     SnapshotPlan& plan) const {
  if (now < now_) return std::make_error_code(std::errc::invalid_argument);
  LogUsage usage;
  if (auto ec = GetLogUsage(usage)) return ec;

  const auto limit = [](std::optional<uint64_t> value) {
    return quorumkit_raft_snapshot_threshold{value.has_value(), value.value_or(0)};
  };
  const quorumkit_raft_snapshot_policy limits{limit(policy.max_log_entries), limit(policy.max_log_bytes),
                                              limit(policy.max_age_ms), policy.min_gap};

  const auto bytes = usage.since_snapshot.bytes;
  quorumkit_raft_snapshot_sample sample{
      usage.snapshot.index, usage.applied, bytes.has_value(), bytes.value_or(0), QUORUMKIT_RAFT_CHANGE_QUIET, 0, now};
  if (usage.changes) {
    const auto oldest = usage.changes->oldest_ms;
    sample.change = oldest ? QUORUMKIT_RAFT_CHANGE_TIMED : QUORUMKIT_RAFT_CHANGE_RECOVERED;
    sample.oldest_ms = oldest.value_or(0);
  }

  quorumkit_raft_snapshot_plan result;
  if (!quorumkit_raft_plan_snapshot(&limits, &sample, static_cast<uint8_t>(request), &result)) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  // Every scheduled deadline is strictly later than now, so zero can
  // only mean no alarm. UINT64_MAX is a valid final tick.
  plan = {usage, static_cast<SnapshotPlan::Action>(result.action), std::nullopt};
  if (result.deadline_ms) plan.deadline_ms = result.deadline_ms;
  return {};
}

std::error_code Driver::SaveSnapshot(TimeMs now, const CaptureSnapshot& capture) {
  return SaveSnapshotAt(now, applied_, capture);
}

std::error_code Driver::SaveSnapshotAt(TimeMs now, uint64_t through, const CaptureSnapshot& capture) {
  Status before;
  if (auto ec = BeginEvent(now, before)) {
    return ec;
  }

  std::error_code result;
  try {
    result = replica_->CaptureAt(through, capture);
  } catch (...) {
    // No publication result means either image could be on disk.
    // Preserve the exception for the host and stop further traffic.
    StopEvent(std::make_error_code(std::errc::io_error));
    throw;
  }
  return EndEvent(before, result);
}

std::error_code Driver::PrepareSnapshot(TimeMs now, SnapshotCut& cut) {
  Status before;
  if (auto ec = BeginEvent(now, before)) {
    return ec;
  }

  SnapshotCut next;
  if (auto ec = EndEvent(before, replica_->SnapshotAt(applied_, next.metadata_))) {
    return ec;
  }

  next.origin_ = origin_;
  cut = std::move(next);
  return {};
}

std::error_code Driver::PublishSnapshot(TimeMs now, const SnapshotCut& cut, const CaptureSnapshot& publish) {
  // The same group can reopen with the same term, position and voters.
  // Only the driver that chose this cut can vouch for the staged bytes.
  if (cut.origin_ != origin_) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  // The applied prefix cannot change. CaptureAt rejects a cut overtaken
  // by another snapshot and leaves every entry after the cut in the log.
  return SaveSnapshotAt(now, cut.metadata_.position.index, publish);
}

std::error_code Driver::CompleteSnapshotInstall(TimeMs now, uint64_t id, const StagedInstall* stage,
                                                protocol::SnapshotResponse& reply, InstallProgress* progress) {
  // Even a rejected owner event must clear the caller's previous observation.
  if (progress) *progress = {};

  Status before;
  if (auto ec = BeginEvent(now, before)) {
    return ec;
  }

  protocol::SnapshotResponse response;
  const auto old_commit = replica_->CommitIndex();
  std::error_code result;
  try {
    result = replica_->InstallSnapshot(id, stage, response, progress);
  } catch (...) {
    // Loading the application can fail after the log has moved.
    StopEvent(std::make_error_code(std::errc::io_error));
    throw;
  }

  // Loading the image already applied this prefix. Skip it when
  // EndEvent delivers the remaining entries to the application.
  if (!result && replica_->CommitIndex() > old_commit) {
    applied_ = replica_->CommitIndex();
  }

  if (auto ec = EndEvent(before, result)) {
    return ec;
  }

  reply = response;
  return {};
}

}  // namespace quorumkit::raft
