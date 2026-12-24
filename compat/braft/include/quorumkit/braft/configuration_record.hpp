#ifndef QUORUMKIT_BRAFT_CONFIGURATION_RECORD_HPP
#define QUORUMKIT_BRAFT_CONFIGURATION_RECORD_HPP

#include <string_view>
#include <system_error>

#include "quorumkit/raft/types.hpp"

namespace quorumkit::braft {

// Decode the payload of a braft configuration record. A joint record
// has both new and old voters. On error the output is unchanged.
[[nodiscard]] std::error_code DecodeConfiguration(std::string_view payload, raft::VoterConfiguration& voters);

}  // namespace quorumkit::braft

#endif
