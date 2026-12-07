#ifndef QUORUMKIT_BRAFT_ELECTION_TIMING_HPP
#define QUORUMKIT_BRAFT_ELECTION_TIMING_HPP

#include <algorithm>
#include <cstdint>
#include <optional>

namespace quorumkit::braft {

struct ElectionTiming {
  uint32_t timeout_ms;
  uint32_t jitter_ms;
  uint32_t heartbeat_ms;
};

// Match braft's jitter cap and heartbeat interval. With a short election
// timeout, keep the heartbeat interval below the election deadline.
inline std::optional<ElectionTiming> ResolveElectionTiming(int timeout_ms, int heartbeat_factor = 10,
                                                           int max_delay_ms = 1000) {
  if (timeout_ms < 2 || heartbeat_factor < 2 || max_delay_ms < 0) {
    return std::nullopt;
  }

  return ElectionTiming{
      .timeout_ms = static_cast<uint32_t>(timeout_ms),
      .jitter_ms = static_cast<uint32_t>(std::min(timeout_ms, max_delay_ms)),
      .heartbeat_ms = static_cast<uint32_t>(std::min(timeout_ms - 1, std::max(10, timeout_ms / heartbeat_factor)))};
}

}  // namespace quorumkit::braft

#endif
