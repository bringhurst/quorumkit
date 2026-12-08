#ifndef QUORUMKIT_BRAFT_SNAPSHOT_NAMES_HPP
#define QUORUMKIT_BRAFT_SNAPSHOT_NAMES_HPP

#include <string_view>

namespace quorumkit::braft::detail {

inline constexpr char kSnapshotMetadataName[] = "__raft_snapshot_meta";

[[nodiscard]] inline bool ValidSnapshotPayloadName(std::string_view name) {
  if (name.find('\0') != std::string_view::npos || name == kSnapshotMetadataName ||
      name == "__raft_snapshot_meta.tmp" || name == "__raft_snapshot_meta.quorumkit.tmp") {
    return false;
  }

  for (;;) {
    const auto end = name.find('/');
    const auto component = name.substr(0, end);
    if (component.empty() || component == "." || component == "..") {
      return false;
    }

    if (end == std::string_view::npos) {
      return true;
    }

    name.remove_prefix(end + 1);
  }
}

}  // namespace quorumkit::braft::detail

#endif
