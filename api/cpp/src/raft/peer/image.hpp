#pragma once

#include <string>
#include <string_view>

#include "quorumkit/raft/types.hpp"

namespace quorumkit::raft::peer {

// B installs A's image. Both peers must agree on the group and on how
// to decode a saved result. The local voter name stays in identity.v1.
struct ImageView {
  std::string group;
  std::string format;
  SnapshotMetadata snapshot;
  std::string_view state;  // Borrows the record passed to ReadImage.
};

std::string WriteImage(std::string_view group, std::string_view format, const SnapshotMetadata& snapshot,
                       std::string_view state);
ImageView ReadImage(std::string_view record);
bool Matches(const SnapshotMetadata& left, const SnapshotMetadata& right);

}  // namespace quorumkit::raft::peer
