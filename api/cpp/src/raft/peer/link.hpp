#pragma once

#include <memory>

#include "endpoint.hpp"
#include "quorumkit/raft/peer.h"

namespace quorumkit::raft::peer {

// A step can save a command and produce a reply. Keep that reply here
// until the host has applied every update and asked for the next one.
class Link {
 public:
  virtual ~Link() = default;

  virtual void Wait(uint32_t wait_ms) = 0;
  virtual std::error_code Step(Endpoint& endpoint, TimeMs now) = 0;
  virtual bool HasReply() const = 0;
  virtual void Hold(std::string reply) = 0;
  virtual void Flush(const std::vector<Call>& calls) = 0;
};

quorumkit_raft_peer_result Connect(const ReplicaConfig& config, const char* directory, uint32_t timeout_ms,
                                   std::unique_ptr<Link>& link);

}  // namespace quorumkit::raft::peer
