#ifndef QUORUMKIT_RAFT_TYPES_HPP
#define QUORUMKIT_RAFT_TYPES_HPP

#include <cstdint>
#include <string>
#include <vector>

namespace quorumkit::raft {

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

// Consensus metadata at the last included log entry. The storage backend
// describes the snapshot payload separately.
struct SnapshotMetadata {
  LogPosition position;
  VoterConfiguration voters;
};

}  // namespace quorumkit::raft

#endif
