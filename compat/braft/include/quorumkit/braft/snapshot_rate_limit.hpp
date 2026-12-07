#ifndef QUORUMKIT_BRAFT_SNAPSHOT_RATE_LIMIT_HPP
#define QUORUMKIT_BRAFT_SNAPSHOT_RATE_LIMIT_HPP

#include <chrono>
#include <cstddef>
#include <functional>

namespace quorumkit::braft {

// Share a byte budget across snapshot transfers. Reserve returns up to the
// requested byte count without waiting. The callbacks may run concurrently
// and must not throw or call back into the replica.
struct SnapshotRateLimit {
  std::function<std::size_t(std::size_t requested)> reserve;
  std::function<void(std::size_t reserved, std::size_t used, std::chrono::microseconds elapsed)> return_unused{};

  // The live downloader uses this delay when a chunk must be retried.
  std::function<std::chrono::milliseconds()> retry_delay{};
};

}  // namespace quorumkit::braft

#endif
