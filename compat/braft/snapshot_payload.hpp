#ifndef QUORUMKIT_BRAFT_SNAPSHOT_PAYLOAD_HPP
#define QUORUMKIT_BRAFT_SNAPSHOT_PAYLOAD_HPP

#include "quorumkit/braft/snapshot_manifest.hpp"

namespace quorumkit::braft::detail {

// Open every listed payload file before recovery uses the snapshot as a
// new log base. Application-level checksums are checked by the application.
[[nodiscard]] std::error_code LoadRestorableSnapshot(const std::filesystem::path& storage,
                                                     std::optional<PublishedSnapshot>& snapshot);

// Link a regular file from a locked snapshot directory into a private stage.
[[nodiscard]] std::optional<uint64_t> LinkSnapshotPayload(int root, std::string_view name,
                                                          const std::filesystem::path& path, uint64_t budget);

// The caller holds the replica directory lock and has no active snapshot work.
[[nodiscard]] std::error_code RemoveAbandonedSnapshots(const std::filesystem::path& storage);

}  // namespace quorumkit::braft::detail

#endif
