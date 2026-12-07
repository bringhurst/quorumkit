#ifndef QUORUMKIT_BRAFT_MERGED_HARD_STATE_HPP
#define QUORUMKIT_BRAFT_MERGED_HARD_STATE_HPP

#include <memory>

#include "quorumkit/braft/hard_state.hpp"

namespace quorumkit::braft::detail {

class MergedHardState {
 public:
  virtual ~MergedHardState() = default;
  [[nodiscard]] virtual std::error_code Load(HardState& state) const = 0;
  [[nodiscard]] virtual std::error_code Save(const HardState& state) = 0;
};

[[nodiscard]] std::unique_ptr<MergedHardState> OpenMergedHardState(const std::filesystem::path& directory,
                                                                   const std::string& key, std::error_code& ec);

}  // namespace quorumkit::braft::detail

#endif
