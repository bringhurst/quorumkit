#ifndef QUORUMKIT_RECOVERY_HPP
#define QUORUMKIT_RECOVERY_HPP

#include <cstdint>
#include <functional>
#include <optional>
#include <system_error>
#include <vector>

#include "quorumkit/replica.hpp"
#include "quorumkit/storage.hpp"

namespace quorumkit {

struct RecoveredReplica {
  Replica replica;
  TermVote term_vote;
  std::vector<uint64_t> log_terms;
};

using VerifySnapshot = std::function<std::error_code(LogPosition)>;

// Recover a replica from a snapshot position and the durable log suffix.
// The verifier checks that the snapshot is published before recovery can
// discard a conflicting suffix or advance a log that ends before the snapshot.
[[nodiscard]] std::optional<RecoveredReplica> RecoverReplica(Storage& storage, LogPosition snapshot,
                                                             const VerifySnapshot& verify_snapshot,
                                                             std::error_code& ec);

}  // namespace quorumkit

#endif
