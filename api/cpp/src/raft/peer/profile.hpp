#pragma once

#include <cstddef>

namespace quorumkit::raft::peer {

// A learner can join after capture. Reserve space for its route and
// both voter lists even when the leader has the only vote today.
inline constexpr std::size_t kCommand = 64 * 1024 * 1024;
inline constexpr std::size_t kSnapshotState = 64 * 1024 * 1024;
inline constexpr std::size_t kPacket = 68 * 1024 * 1024;
inline constexpr std::size_t kName = 256;
inline constexpr std::size_t kVoters = 512;

// Each name and each list starts with a four-byte count. The store
// wraps these records in a separate length field.
inline constexpr std::size_t kNameField = 4 + kName;
inline constexpr std::size_t kRoster = 4 + kVoters * kNameField;
inline constexpr std::size_t kIdentity = 2 * kNameField + kRoster;
inline constexpr std::size_t kImage = 16 + 2 * kRoster + 4 + kSnapshotState;
inline constexpr std::size_t kInstallHeader = 1 + 3 * kNameField + 8;
static_assert(kInstallHeader + kImage <= kPacket);

}  // namespace quorumkit::raft::peer
