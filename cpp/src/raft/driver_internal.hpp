#ifndef QUORUMKIT_DRIVER_INTERNAL_HPP
#define QUORUMKIT_DRIVER_INTERNAL_HPP

#include <algorithm>
#include <limits>

#include "replica_state.hpp"

namespace quorumkit::raft {
namespace detail {

inline TimeMs After(TimeMs now, TimeMs delay) {
  return now + std::min(delay, std::numeric_limits<TimeMs>::max() - now);
}

inline bool ValidTiming(uint32_t timeout_ms, uint32_t heartbeat_ms) {
  return heartbeat_ms != 0 && timeout_ms > heartbeat_ms;
}

}  // namespace detail

struct Driver::PendingAppend {
  std::shared_ptr<const AppendWrite::Ticket> ticket;
  Status before;
  protocol::AppendHeader header;
  detail::ReplicaState::PreparedAppend plan;
};

}  // namespace quorumkit::raft

#endif
