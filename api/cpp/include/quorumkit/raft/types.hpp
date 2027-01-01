#ifndef QUORUMKIT_RAFT_TYPES_HPP
#define QUORUMKIT_RAFT_TYPES_HPP

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace quorumkit::raft {

using TimeMs = uint64_t;

struct LogPosition {
  uint64_t term;
  uint64_t index;
};

struct AppliedData {
  LogPosition position;
  std::string data;
};

struct VoterConfiguration {
  std::vector<std::string> peers;
  std::vector<std::string> old_peers;
};

// The voter lists cover the applied prefix. The configuration index is
// the last configuration entry in that prefix or the snapshot base.
struct MembershipView {
  std::string group;
  uint64_t term = 0;
  uint64_t applied = 0;
  uint64_t configuration_index = 0;
  VoterConfiguration voters;

  // The leader's current goal during catch-up or a configuration change.
  // A new leader can abandon a learner that was still catching up.
  std::optional<std::vector<std::string>> target;
};

// Consensus metadata at the last included log entry. The storage backend
// describes the snapshot payload separately.
struct SnapshotMetadata {
  LogPosition position;
  VoterConfiguration voters;
};

}  // namespace quorumkit::raft

#endif
