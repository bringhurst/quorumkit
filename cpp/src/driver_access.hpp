#ifndef QUORUMKIT_DRIVER_ACCESS_HPP
#define QUORUMKIT_DRIVER_ACCESS_HPP

#include "quorumkit/driver.hpp"
#include "replica_state.hpp"

namespace quorumkit::detail {

// Legacy adapter support. Standalone clients use ReplicaView and complete
// every request they take from the outbox.
struct DriverAccess {
  static std::error_code GetStatus(const Driver& driver, Status& status) { return driver.GetStatus(status); }

  static bool ExpectsReply(const Driver& driver, const RequestToken& token, TimeMs now) {
    Status status;
    return !driver.GetStatus(status) && driver.ExpectsReply(token, now, status);
  }

  static void Drop(Driver& driver, const RequestToken& token) { (void)driver.Complete(driver.now_, token, nullptr); }
};

}  // namespace quorumkit::detail

#endif
