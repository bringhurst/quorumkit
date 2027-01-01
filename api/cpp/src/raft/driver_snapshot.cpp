#include <utility>

#include "quorumkit/raft/driver.hpp"
#include "replica_state.hpp"

namespace quorumkit::raft {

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

std::error_code Driver::SaveSnapshot(TimeMs now, const CaptureSnapshot& capture) {
  Status before;
  if (auto ec = BeginEvent(now, before)) {
    return ec;
  }

  return EndEvent(before, replica_->CaptureAt(applied_, capture));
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
  const auto result = replica_->InstallSnapshot(id, stage, response, progress);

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
