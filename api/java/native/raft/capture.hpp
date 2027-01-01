// Can Java start encoding on this voter? Keep the credit on the bridge
// across the Java codec calls. Only the opening thread can publish it.
#pragma once

#include <memory>
#include <utility>

#include "bytes.hpp"
#include "capture_host.hpp"
#include "endpoint.hpp"

namespace quorumkit::raft::java {

// An absent Java threshold travels as zero. Both checks read the same
// fields in the same order as NativeDriver.policy.
inline SnapshotPolicy ReadPolicy(peer::Reader& input) {
  const auto limit = [&]() -> std::optional<uint64_t> {
    const auto value = input.Number();
    if (value == 0) return std::nullopt;
    return value;
  };
  return {limit(), limit(), limit(), input.Number()};
}

class SnapshotJob final {
 public:
  int32_t Reserve(peer::Endpoint& voter, const quorumkit_raft_capture_pool& pool, TimeMs now, peer::Reader input,
                  uint64_t* out) {
    if (ticket_) return QUORUMKIT_RAFT_PEER_BUSY;

    peer::CaptureRequest request;
    request.policy = ReadPolicy(input);
    request.check = static_cast<SnapshotCheck>(input.Byte());
    request.profile = {input.Number(), input.Number(), input.Number(), input.Number()};
    request.minimum = input.Number();
    request.deadline = input.Number();
    if (input.Byte()) request.free_bytes = input.Number();
    request.pool_ms = input.Number();
    if (input.Byte()) request.grace = {input.Number(), input.Number()};
    input.End();

    // In addition to the original state and codec scratch, the bridge
    // can hold the Request, its byte array and a confined native copy.
    auto& profile = request.profile;
    if (profile.max_state_bytes > peer::kSnapshotState || profile.host_bytes < profile.max_state_bytes ||
        profile.host_bytes > UINT64_MAX - 3 * profile.max_state_bytes) {
      return QUORUMKIT_RAFT_PEER_INVALID;
    }
    profile.host_bytes += 3 * profile.max_state_bytes;

    // The ticket never leaves this bridge. The endpoint checks the
    // original lease again even if a simulated disk has reopened.
    quorumkit_raft_capture_admission offer;
    const auto status = peer::Admission(0, voter.ReserveCapture(pool.pool, now, request), offer);
    if (status != QUORUMKIT_RAFT_PEER_OK) return status;
    ticket_.reset(offer.ticket);
    out[0] = offer.outcome;
    out[1] = offer.trigger;
    out[2] = offer.index;
    out[3] = offer.retry_ms;
    return QUORUMKIT_RAFT_PEER_OK;
  }

  std::error_code Publish(peer::Endpoint& voter, TimeMs now, std::string_view data) {
    if (!ticket_ || !ticket_->lease) throw std::logic_error("No Raft snapshot reservation");
    auto lease = std::move(*ticket_->lease);
    ticket_->lease.reset();
    return voter.PublishCapture(now, std::move(lease), data);
  }

  void Release() noexcept { ticket_.reset(); }

 private:
  std::unique_ptr<quorumkit_raft_capture_ticket> ticket_;
};

}  // namespace quorumkit::raft::java
