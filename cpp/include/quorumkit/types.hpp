#ifndef QUORUMKIT_TYPES_HPP
#define QUORUMKIT_TYPES_HPP

#include <string>
#include <vector>

#include "quorumkit.h"

namespace quorumkit {

using HardState = quorumkit_hard_state;
using LogPosition = quorumkit_log_position;
using VoteRequest = quorumkit_vote_request;
using VoteResult = quorumkit_vote_result;
using VoteReply = quorumkit_vote_reply;
using Match = quorumkit_match;
using Status = quorumkit_status;
using AppendResult = quorumkit_append_result;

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

}  // namespace quorumkit

#endif
