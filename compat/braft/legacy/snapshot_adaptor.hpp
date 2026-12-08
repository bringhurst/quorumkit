#ifndef QUORUMKIT_BRAFT_LEGACY_SNAPSHOT_ADAPTOR_HPP
#define QUORUMKIT_BRAFT_LEGACY_SNAPSHOT_ADAPTOR_HPP

#include "snapshot.hpp"

namespace quorumkit::braft::legacy {

// Copy the logical payload from a private download stage into a writer.
// The writer owns the destination. It can publish only after each file
// has synced and closed.
[[nodiscard]] std::error_code CopySnapshotPayload(const StagedSnapshot& stage, ::braft::SnapshotWriter& writer,
                                                  ::braft::FileSystemAdaptor* adaptor);

#ifdef QUORUMKIT_BRAFT_FILE_READER
// Keep the caller's reader alive as long as requests can use the image.
// The reader must already pin the published snapshot.
[[nodiscard]] std::error_code ExportSnapshotPayload(std::shared_ptr<::braft::SnapshotReader> reader,
                                                    ::braft::FileSystemAdaptor* adaptor, SnapshotManifest manifest,
                                                    const ExportImage& publish, SnapshotExport& offer);
#endif

}  // namespace quorumkit::braft::legacy

#endif
