#ifndef QUORUMKIT_RAFT_RECOVERY_HPP
#define QUORUMKIT_RAFT_RECOVERY_HPP

#include <cstdint>
#include <functional>
#include <optional>
#include <system_error>
#include <vector>

#include "quorumkit/raft/storage.hpp"

namespace quorumkit::raft {

struct RecoveredLog {
  TermVote term_vote;
  LogPosition last_log;
  std::vector<uint64_t> log_terms;
};

using VerifySnapshot = std::function<std::error_code(LogPosition)>;

// Recover the term, vote, and log suffix after a snapshot. The caller maps
// the durable vote's peer name to a local ID when it creates the replica.
// The verifier checks publication before recovery can discard log entries.
[[nodiscard]] std::optional<RecoveredLog> RecoverLog(Storage& storage, LogPosition snapshot,
                                                     const VerifySnapshot& verify_snapshot, std::error_code& ec);

}  // namespace quorumkit::raft

#endif
