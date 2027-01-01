#ifndef QUORUMKIT_DRIVER_ACCESS_HPP
#define QUORUMKIT_DRIVER_ACCESS_HPP

#include "quorumkit/raft/driver.hpp"

namespace quorumkit::raft::detail {

// Packet adapters check the request ticket before decoding a reply.
struct DriverAccess {
  static std::error_code GetStatus(const Driver& driver, Status& status);
  static MembershipView LocalChangeGuard(const Driver& driver);
  static std::error_code Published(const Driver& driver, SnapshotMetadata& image);
  static bool ReplayingSnapshot(const Driver& driver);
  static bool QueuedSnapshot(const Driver& driver);
  static bool NoteSnapshotOffer(Driver& driver, const RequestToken& token);
  static void SnapshotCredit(Driver& driver, std::function<bool(std::string_view, TimeMs)> check);
  static bool ExpectsReply(const Driver& driver, const RequestToken& token, TimeMs now);
  static void Drop(Driver& driver, const RequestToken& token);
};

}  // namespace quorumkit::raft::detail

#endif
