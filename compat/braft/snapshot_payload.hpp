#ifndef QUORUMKIT_BRAFT_SNAPSHOT_PAYLOAD_HPP
#define QUORUMKIT_BRAFT_SNAPSHOT_PAYLOAD_HPP

#include "quorumkit/braft/snapshot_manifest.hpp"

namespace quorumkit::braft::detail {

// Open every listed payload file before recovery uses the snapshot as a
// new log base. Application-level checksums are checked by the application.
[[nodiscard]] std::error_code LoadRestorableSnapshot(const std::filesystem::path& storage,
                                                     std::optional<PublishedSnapshot>& snapshot);

// The caller holds the replica directory lock and has no active snapshot work.
[[nodiscard]] std::error_code RemoveAbandonedSnapshots(const std::filesystem::path& storage);

}  // namespace quorumkit::braft::detail

#endif
