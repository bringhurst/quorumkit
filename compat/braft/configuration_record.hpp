#ifndef QUORUMKIT_BRAFT_CONFIGURATION_RECORD_HPP
#define QUORUMKIT_BRAFT_CONFIGURATION_RECORD_HPP

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <system_error>

#include "quorumkit/types.hpp"

namespace quorumkit::braft::detail {

[[nodiscard]] std::error_code DecodeConfiguration(std::string_view bytes, VoterConfiguration& voters);
[[nodiscard]] std::error_code EncodeConfiguration(std::span<const std::string> voters,
                                                  std::span<const std::string> old_voters, std::size_t max_bytes,
                                                  std::string& bytes);

}  // namespace quorumkit::braft::detail

#endif
