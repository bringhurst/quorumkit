#ifndef QUORUMKIT_RAFT_STORAGE_HPP
#define QUORUMKIT_RAFT_STORAGE_HPP

#include <cstdint>
#include <optional>
#include <string>
#include <system_error>

#include "quorumkit/raft/log_storage.hpp"

namespace quorumkit::raft {

struct TermVote {
  uint64_t term = 0;
  std::optional<std::string> voted_for;
};

// The replica owns this store. It calls storage methods on the driver
// thread or on the worker running an append job. Calls do not overlap.
// Return errors without throwing.
class Storage : public LogStorage {
 public:
  // Return the durable term and vote. A retry can reuse them without writing.
  [[nodiscard]] virtual std::error_code LoadTermVote(TermVote& state) const = 0;

  // Write and sync the term and vote together before returning success.
  [[nodiscard]] virtual std::error_code SaveTermVote(const TermVote& state) = 0;
};

}  // namespace quorumkit::raft

#endif
