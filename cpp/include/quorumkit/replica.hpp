#ifndef QUORUMKIT_REPLICA_HPP
#define QUORUMKIT_REPLICA_HPP

#include <memory>
#include <optional>

#include "quorumkit.h"

namespace quorumkit {

using HardState = quorumkit_hard_state;
using LogPosition = quorumkit_log_position;
using VoteRequest = quorumkit_vote_request;
using VoteResult = quorumkit_vote_result;

class Replica final {
 public:
  [[nodiscard]] static std::optional<Replica> Create(HardState hard_state, LogPosition last_log) {
    if (!quorumkit_initialize()) {
      return std::nullopt;
    }

    auto* replica = quorumkit_replica_create(hard_state, last_log);
    if (replica == nullptr) {
      return std::nullopt;
    }

    return Replica{replica};
  }

  // The host writes the new term and vote to storage before replying.
  [[nodiscard]] VoteResult RequestVote(VoteRequest request) { return quorumkit_request_vote(replica_.get(), request); }

 private:
  explicit Replica(quorumkit_replica* replica) : replica_{replica, quorumkit_replica_destroy} {}

  std::unique_ptr<quorumkit_replica, decltype(&quorumkit_replica_destroy)> replica_;
};

}  // namespace quorumkit

#endif
