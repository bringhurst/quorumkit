#ifndef QUORUMKIT_BRAFT_HARD_STATE_CODEC_HPP
#define QUORUMKIT_BRAFT_HARD_STATE_CODEC_HPP

#include "quorumkit/braft/hard_state.hpp"

namespace quorumkit::braft::detail {

inline constexpr std::size_t kMaxHardStateBytes = 4096;

[[nodiscard]] std::error_code ReadHardStateFile(const std::filesystem::path& directory,
                                                std::optional<HardState>& state);
[[nodiscard]] std::error_code DecodeHardState(const std::string& payload, HardState& state);
[[nodiscard]] std::error_code EncodeHardState(const HardState& state, std::string& payload);

}  // namespace quorumkit::braft::detail

#endif
