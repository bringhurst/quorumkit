#ifndef QUORUMKIT_BRAFT_HARD_STATE_HPP
#define QUORUMKIT_BRAFT_HARD_STATE_HPP

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <system_error>

namespace quorumkit::braft {

struct HardState {
  std::int64_t term = 1;
  std::optional<std::string> voted_for;
};

// The directory is the replica's data/raft_meta. The caller owns it alone.
// A missing metadata file in that directory means a fresh replica.
[[nodiscard]] std::error_code LoadHardState(const std::filesystem::path& directory, HardState& state);

// Write the braft metadata file and sync the directory before returning
// success.
[[nodiscard]] std::error_code SaveHardState(const std::filesystem::path& directory, const HardState& state);

}  // namespace quorumkit::braft

#endif
