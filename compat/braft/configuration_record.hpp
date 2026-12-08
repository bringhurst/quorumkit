#ifndef QUORUMKIT_BRAFT_DETAIL_CONFIGURATION_RECORD_HPP
#define QUORUMKIT_BRAFT_DETAIL_CONFIGURATION_RECORD_HPP

#include <cstddef>
#include <span>
#include <string>
#include <system_error>

#include "quorumkit/braft/configuration_record.hpp"

namespace quorumkit::braft::detail {

[[nodiscard]] std::error_code EncodeConfiguration(std::span<const std::string> voters,
                                                  std::span<const std::string> old_voters, std::size_t max_bytes,
                                                  std::string& bytes);

}  // namespace quorumkit::braft::detail

#endif
