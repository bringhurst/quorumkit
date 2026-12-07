#ifndef QUORUMKIT_BRAFT_SNAPSHOT_PAYLOAD_HPP
#define QUORUMKIT_BRAFT_SNAPSHOT_PAYLOAD_HPP

#include "quorumkit/braft/snapshot_manifest.hpp"

namespace quorumkit::braft::detail {

// Open every listed payload file before recovery uses the snapshot as a
// new log base. Application-level checksums are checked by the application.
[[nodiscard]] std::error_code LoadRestorableSnapshot(const std::filesystem::path& storage,
                                                     std::optional<PublishedSnapshot>& snapshot);

}  // namespace quorumkit::braft::detail

#endif
