#ifndef QUORUMKIT_BRAFT_LEGACY_SNAPSHOT_HPP
#define QUORUMKIT_BRAFT_LEGACY_SNAPSHOT_HPP

#include <braft/raft.h>

#include "quorumkit/braft/snapshot_manifest.hpp"

namespace quorumkit::braft::legacy {

[[nodiscard]] std::error_code SaveSnapshot(::braft::StateMachine& machine, const std::filesystem::path& directory,
                                           std::vector<SnapshotFile>& files);
[[nodiscard]] std::error_code LoadSnapshot(::braft::StateMachine& machine, const std::filesystem::path& directory,
                                           const SnapshotManifest& manifest);

}  // namespace quorumkit::braft::legacy

#endif
