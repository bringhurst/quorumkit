#include "driver_access.hpp"

#include "quorumkit/raft/replica.hpp"

namespace quorumkit::raft::detail {

// After a restart the driver reuses request number 7. Does the old reply
// count? ExpectsReply checks which driver issued the request. The adapter
// can discard a late reply before it spends time decoding the packet.

std::error_code DriverAccess::GetStatus(const Driver& driver, Status& status) { return driver.GetStatus(status); }

bool DriverAccess::ExpectsReply(const Driver& driver, const RequestToken& token, TimeMs now) {
  Status status;
  return !driver.GetStatus(status) && driver.ExpectsReply(token, now, status);
}

void DriverAccess::Drop(Driver& driver, const RequestToken& token) {
  (void)driver.Complete(driver.now_, token, nullptr);
}

}  // namespace quorumkit::raft::detail
