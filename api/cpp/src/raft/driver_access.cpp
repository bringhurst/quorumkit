#include "driver_access.hpp"

#include <algorithm>
#include <utility>

#include "replica_state.hpp"

namespace quorumkit::raft::detail {

// After a restart the driver reuses request number 7. Does the old reply
// count? ExpectsReply checks which driver issued the request. The adapter
// can discard a late reply before it spends time decoding the packet.

std::error_code DriverAccess::GetStatus(const Driver& driver, Status& status) { return driver.GetStatus(status); }

MembershipView DriverAccess::LocalChangeGuard(const Driver& driver) { return driver.replica_->LocalChangeGuard(); }

std::error_code DriverAccess::Published(const Driver& driver, SnapshotMetadata& image) {
  Status status;
  if (auto ec = driver.GetStatus(status)) {
    return ec;
  }

  // A later promotion can change both live lists. The image must still
  // describe the voters at its own last included entry.
  image = {driver.replica_->SnapshotPosition(), driver.replica_->SnapshotVoters()};
  return {};
}

bool DriverAccess::ReplayingSnapshot(const Driver& driver) {
  return driver.replica_->ReplayingSnapshot(driver.applied_);
}

void DriverAccess::SnapshotCredit(Driver& driver, std::function<bool(std::string_view, TimeMs)> check) {
  driver.snapshot_credit_ = std::move(check);
}

bool DriverAccess::NoteSnapshotOffer(Driver& driver, const RequestToken& token) {
  return driver.replica_->NoteSnapshotOffer(token.peer, token.id);
}

bool DriverAccess::QueuedSnapshot(const Driver& driver) {
  return std::ranges::any_of(
      driver.outgoing_, [](const OutboundRequest& request) { return request.token.kind == RequestKind::kSnapshot; });
}

bool DriverAccess::ExpectsReply(const Driver& driver, const RequestToken& token, TimeMs now) {
  Status status;
  return !driver.GetStatus(status) && driver.ExpectsReply(token, now, status);
}

void DriverAccess::Drop(Driver& driver, const RequestToken& token) {
  (void)driver.Complete(driver.now_, token, nullptr);
}

}  // namespace quorumkit::raft::detail
