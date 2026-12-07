#ifndef QUORUMKIT_REPLICA_HPP
#define QUORUMKIT_REPLICA_HPP

#include <memory>
#include <optional>
#include <span>

#include "quorumkit.h"

namespace quorumkit {

using HardState = quorumkit_hard_state;
using LogPosition = quorumkit_log_position;
using VoteRequest = quorumkit_vote_request;
using VoteResult = quorumkit_vote_result;
using AppendResult = quorumkit_append_result;

struct LogView {
  LogPosition base{};
  std::span<const uint64_t> terms;
  uint64_t committed = 0;
};

struct AppendRequest {
  uint64_t term;
  LogPosition previous;
  std::span<const uint64_t> terms;
  uint64_t leader_commit;
};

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

  [[nodiscard]] bool PreVote(uint64_t term, LogPosition last_log) const {
    return quorumkit_pre_vote(replica_.get(), term, last_log);
  }

  // The host writes the new term and vote to storage before replying.
  [[nodiscard]] VoteResult RequestVote(VoteRequest request) { return quorumkit_request_vote(replica_.get(), request); }

  // An empty result means the inputs are invalid. A rejected append can still
  // change the term and vote. Persist changes before replying.
  [[nodiscard]] std::optional<AppendResult> AppendEntries(LogView log, AppendRequest request) {
    AppendResult result;
    if (!quorumkit_append_entries(
            replica_.get(), {log.base, {log.terms.data(), log.terms.size()}, log.committed},
            {request.term, request.previous, {request.terms.data(), request.terms.size()}, request.leader_commit},
            &result)) {
      return std::nullopt;
    }

    return result;
  }

 private:
  explicit Replica(quorumkit_replica* replica) : replica_{replica, quorumkit_replica_destroy} {}

  std::unique_ptr<quorumkit_replica, decltype(&quorumkit_replica_destroy)> replica_;
};

}  // namespace quorumkit

#endif
