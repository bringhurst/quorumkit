#ifndef QUORUMKIT_BRAFT_LOG_METADATA_HPP
#define QUORUMKIT_BRAFT_LOG_METADATA_HPP

#include <cstdint>
#include <filesystem>
#include <optional>
#include <system_error>

namespace quorumkit::braft {

// Read log_meta from a braft segment directory. Return no index if the file
// does not exist. The caller checks for left over segments before creating it.
[[nodiscard]] std::error_code LoadFirstLogIndex(const std::filesystem::path& directory, std::optional<int64_t>& index);

// Sync the new log_meta before discarding segments before this index.
[[nodiscard]] std::error_code SaveFirstLogIndex(const std::filesystem::path& directory, int64_t index);

}  // namespace quorumkit::braft

#endif
