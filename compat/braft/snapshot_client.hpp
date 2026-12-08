#ifndef QUORUMKIT_BRAFT_SNAPSHOT_CLIENT_HPP
#define QUORUMKIT_BRAFT_SNAPSHOT_CLIENT_HPP

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <stop_token>

#include "quorumkit/braft/rpc.hpp"

namespace quorumkit::braft::detail {

[[nodiscard]] std::error_code FetchSnapshotChunk(brpc::Channel& channel, const RpcPacket& request, RpcPacket& response,
                                                 std::stop_token stop);

inline std::error_code WaitForSnapshotRetry(std::chrono::steady_clock::duration elapsed,
                                            std::chrono::milliseconds window, std::chrono::milliseconds delay,
                                            std::stop_token stop) {
  using Clock = std::chrono::steady_clock;
  const auto canceled = std::make_error_code(std::errc::operation_canceled);
  if (stop.stop_requested()) {
    return canceled;
  }

  delay = std::clamp(delay, std::chrono::milliseconds(1), window);
  const auto timeout = std::make_error_code(std::errc::timed_out);
  if (elapsed + delay >= window) {
    return timeout;
  }

  const auto started = Clock::now();
  std::condition_variable_any ready;
  std::mutex mutex;
  std::unique_lock lock(mutex);
  ready.wait_for(lock, stop, delay, [] { return false; });
  if (stop.stop_requested()) {
    return canceled;
  }

  return elapsed + (Clock::now() - started) >= window ? timeout : std::error_code{};
}

}  // namespace quorumkit::braft::detail

#endif
