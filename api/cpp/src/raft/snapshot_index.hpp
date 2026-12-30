#pragma once

#include <cstdint>

namespace quorumkit::raft::detail {

// A cut includes its last entry. Even an empty suffix must store the
// next index in a signed 64-bit field. The final entry can still be read.
constexpr bool ValidSnapshotIndex(uint64_t index) { return index > 0 && index < INT64_MAX; }

}  // namespace quorumkit::raft::detail
