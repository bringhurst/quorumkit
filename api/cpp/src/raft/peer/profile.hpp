#pragma once

#include <cstddef>
#include <span>
#include <string>
#include <string_view>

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
// Magic, version, group, format, position, lists, state and CRC-32.
inline constexpr std::size_t kImage = 5 + 2 * kNameField + 16 + 2 * kRoster + 4 + kSnapshotState + 4;
inline constexpr std::size_t kInstallHeader = 1 + 3 * kNameField + 8;
static_assert(kInstallHeader + kImage <= kPacket);

bool ValidName(std::string_view name);

// A learner can start with no voters. An image needs at least one
// current voter. Each half of a joint configuration has its own limit.
bool ValidRoster(std::span<const std::string> voters);

}  // namespace quorumkit::raft::peer
