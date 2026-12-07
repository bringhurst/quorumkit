#ifndef QUORUMKIT_BRAFT_SNAPSHOT_DIRECTORIES_HPP
#define QUORUMKIT_BRAFT_SNAPSHOT_DIRECTORIES_HPP

#include <cstdint>
#include <filesystem>
#include <map>
#include <system_error>

namespace quorumkit::braft::detail {

using SnapshotDirectories = std::map<int64_t, std::filesystem::path>;

// List published directories in index order. Reject malformed names and links.
[[nodiscard]] std::error_code ListSnapshots(const std::filesystem::path& storage, SnapshotDirectories& snapshots);

}  // namespace quorumkit::braft::detail

#endif
