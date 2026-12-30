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

// The replica owns the store and serializes its calls. During an async
// follower append, the storage worker can save a new term. The driver
// waits for that job before using the store again.
class HardStateStorage {
 public:
  virtual ~HardStateStorage() = default;

  [[nodiscard]] virtual std::error_code Load(HardState& state) const = 0;

  // Write and sync the term and vote together before returning success.
  [[nodiscard]] virtual std::error_code Save(const HardState& state) = 0;
};

// The directory is the replica's data/raft_meta. The caller owns it alone.
// A missing metadata file in that directory means a fresh replica.
[[nodiscard]] std::error_code LoadHardState(const std::filesystem::path& directory, HardState& state);

// Write the braft metadata file and sync the directory before returning
// success.
[[nodiscard]] std::error_code SaveHardState(const std::filesystem::path& directory, const HardState& state);

}  // namespace quorumkit::braft

#endif
