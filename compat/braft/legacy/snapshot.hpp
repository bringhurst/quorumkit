#ifndef QUORUMKIT_BRAFT_LEGACY_SNAPSHOT_HPP
#define QUORUMKIT_BRAFT_LEGACY_SNAPSHOT_HPP

#include <braft/raft.h>
#include <braft/storage.h>

#include "quorumkit/braft/snapshot_manifest.hpp"

namespace quorumkit::braft::legacy {

[[nodiscard]] ::braft::SnapshotStorage* CreateLocalSnapshotStorage(const std::filesystem::path& path);
[[nodiscard]] butil::Status DestroyLocalSnapshotStorage(const std::filesystem::path& path);

[[nodiscard]] std::error_code SaveSnapshot(::braft::StateMachine& machine, const std::filesystem::path& directory,
                                           std::vector<SnapshotFile>& files);
[[nodiscard]] std::error_code SaveSnapshot(::braft::StateMachine& machine, ::braft::SnapshotWriter& writer,
                                           const SnapshotManifest& manifest);
[[nodiscard]] std::error_code LoadSnapshot(::braft::StateMachine& machine, const std::filesystem::path& directory,
                                           const SnapshotManifest& manifest);

}  // namespace quorumkit::braft::legacy

#endif
