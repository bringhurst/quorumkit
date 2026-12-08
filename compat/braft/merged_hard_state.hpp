#ifndef QUORUMKIT_BRAFT_MERGED_HARD_STATE_HPP
#define QUORUMKIT_BRAFT_MERGED_HARD_STATE_HPP

#include <memory>
#include <utility>

#include "quorumkit/braft/hard_state.hpp"

namespace quorumkit::braft::detail {

class MergedHardState {
 public:
  virtual ~MergedHardState() = default;
  [[nodiscard]] std::error_code Load(HardState& state) const {
    std::optional<HardState> stored;
    if (auto ec = Read(stored)) {
      return ec;
    }

    // Recovery treats a missing row as a blank store, not a term-one vote.
    state = std::move(stored).value_or(HardState{.term = 0, .voted_for = std::nullopt});
    return {};
  }

  [[nodiscard]] virtual std::error_code Read(std::optional<HardState>& state) const = 0;
  [[nodiscard]] virtual std::error_code Save(const HardState& state) = 0;
  [[nodiscard]] virtual std::error_code Remove() = 0;
};

class MergedHardStateStore {
 public:
  virtual ~MergedHardStateStore() = default;
  [[nodiscard]] virtual std::unique_ptr<MergedHardState> OpenRow(const std::string& key, std::error_code& ec) = 0;
};

enum class MergedStore { kCreateIfEmpty, kExisting };

[[nodiscard]] std::shared_ptr<MergedHardStateStore> OpenMergedStore(const std::filesystem::path& directory,
                                                                    std::error_code& ec,
                                                                    MergedStore mode = MergedStore::kCreateIfEmpty);

[[nodiscard]] std::unique_ptr<MergedHardState> OpenMergedHardState(const std::filesystem::path& directory,
                                                                   const std::string& key, std::error_code& ec,
                                                                   MergedStore mode = MergedStore::kCreateIfEmpty);

}  // namespace quorumkit::braft::detail

#endif
