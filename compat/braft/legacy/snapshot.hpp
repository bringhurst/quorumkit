#ifndef QUORUMKIT_BRAFT_LEGACY_SNAPSHOT_HPP
#define QUORUMKIT_BRAFT_LEGACY_SNAPSHOT_HPP

#include <braft/raft.h>
#include <braft/storage.h>

#include <functional>
#include <memory>

#include "quorumkit/braft/snapshot_backend.hpp"
#include "quorumkit/braft/snapshot_files.hpp"
#include "quorumkit/braft/snapshot_manifest.hpp"
#include "storage_uri.hpp"

namespace quorumkit::braft::legacy {

using SnapshotExtension = StorageExtension<::braft::SnapshotStorage>;
using SaveImage = std::function<std::error_code(::braft::SnapshotWriter&, const SnapshotManifest&)>;
using LoadImage = std::function<std::error_code(::braft::SnapshotReader&, const raft::SnapshotMetadata&)>;
using ExportImage =
    std::function<std::error_code(const SnapshotManifest&, SnapshotFiles::OpenPayload, SnapshotExport&)>;

struct SnapshotBackendOptions {
  ::braft::FileSystemAdaptor* file_system = nullptr;
  ::braft::SnapshotThrottle* throttle = nullptr;
  ExportImage export_image{};
};

[[nodiscard]] std::shared_ptr<SnapshotBackend> MakeSnapshotBackend(SnapshotExtension extension, SaveImage save,
                                                                   LoadImage load, SnapshotBackendOptions options);

[[nodiscard]] ::braft::SnapshotStorage* CreateLocalSnapshotStorage(const std::filesystem::path& path);
[[nodiscard]] butil::Status DestroyLocalSnapshotStorage(const std::filesystem::path& path);

[[nodiscard]] std::error_code SaveSnapshot(::braft::StateMachine& machine, const std::filesystem::path& directory,
                                           std::vector<SnapshotFile>& files);
[[nodiscard]] std::error_code SaveSnapshot(::braft::StateMachine& machine, ::braft::SnapshotWriter& writer,
                                           const SnapshotManifest& manifest);
[[nodiscard]] std::error_code SaveSnapshotMetadata(::braft::SnapshotWriter& writer, const SnapshotManifest& manifest);
[[nodiscard]] std::error_code LoadSnapshot(::braft::StateMachine& machine, const std::filesystem::path& directory,
                                           const SnapshotManifest& manifest);

}  // namespace quorumkit::braft::legacy

#endif
