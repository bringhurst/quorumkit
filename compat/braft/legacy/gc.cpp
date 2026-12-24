#include <braft/raft.h>
#include <fcntl.h>

#include <cerrno>
#include <utility>
#include <vector>

#include "../merged_hard_state.hpp"
#include "../storage/segment_storage.hpp"
#include "../snapshot_directories.hpp"
#include "../snapshot_payload.hpp"
#include "log_storage.hpp"
#include "meta_storage.hpp"
#include "metadata_paths.hpp"
#include "storage_uri.hpp"

namespace braft {
namespace {

namespace compat = quorumkit::braft;
namespace storage = compat::detail;

using SnapshotStorageExtension = compat::legacy::StorageExtension<SnapshotStorage>;

struct Removal {
  std::optional<std::filesystem::path> path;
  storage::File parent;
  bool staging;
};

std::error_code PrepareRemoval(const std::filesystem::path& path, std::vector<storage::File>& locks,
                               std::vector<Removal>& removals, bool staging = false) {
  if (path.empty()) {
    return {};
  }

  std::error_code error;
  const bool exists = std::filesystem::exists(path, error);
  if (error) {
    return error;
  }

  if (exists) {
    if (auto ec = storage::LockDirectory(path, locks)) {
      return ec;
    }
  }

  const auto parent = path.has_parent_path() ? path.parent_path() : std::filesystem::path{"."};
  storage::File directory(open(parent.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
  if (directory.Get() < 0) {
    return !exists && errno == ENOENT ? std::error_code{} : storage::SysError();
  }

  // Sync the parent again if an earlier removal may have failed to sync it.
  removals.push_back(
      {.path = exists ? std::optional{path} : std::nullopt, .parent = std::move(directory), .staging = staging});
  return {};
}

std::error_code RemoveReplica(const compat::StorageDirectories& paths, const VersionedGroupId& key, bool merged,
                              const std::optional<compat::legacy::LogStorageExtension>& external_log,
                              const std::optional<compat::legacy::MetaStorageExtension>& external_meta,
                              const std::optional<SnapshotStorageExtension>& external_snapshot) {
  if (auto ec = storage::CheckStoragePaths(paths, storage::MissingDirectory::kAllow,
                                           {.log = bool(external_log), .hard_state = bool(external_meta)})) {
    return ec;
  }

  const bool flat = !external_meta && (!merged || !paths.merged_raft_meta.empty());
  const auto local_meta = flat ? paths.raft_meta : std::filesystem::path{};
  const auto local_snapshot = external_snapshot ? std::filesystem::path{} : paths.snapshot;
  std::vector<storage::File> locks;
  const auto root = flat && !merged ? compat::legacy::StandardStorageRoot(paths.log, local_meta, local_snapshot)
                                    : std::filesystem::path{};
  std::error_code error;
  if (!root.empty() && std::filesystem::exists(root, error)) {
    if (auto ec = storage::LockDirectory(root, locks)) {
      return ec;
    }
  }

  if (error) {
    return error;
  }

  std::vector<Removal> removals;
  if (external_snapshot) {
    if (auto ec = PrepareRemoval(paths.snapshot, locks, removals, true)) {
      return ec;
    }
  }

  for (const auto* path : {&paths.log, &local_snapshot, &local_meta}) {
    if (auto ec = PrepareRemoval(*path, locks, removals)) {
      return ec;
    }
  }

  if (flat) {
    if (auto ec = storage::CheckFlatMetadata(local_meta)) {
      return ec;
    }
  }

  if (!local_snapshot.empty() && std::filesystem::exists(local_snapshot, error)) {
    storage::SnapshotDirectories snapshots;
    if (auto ec = storage::ListSnapshots(local_snapshot, snapshots)) {
      return ec;
    }

    for (const auto& [_, path] : snapshots) {
      if (auto ec = storage::LockDirectory(path, locks)) {
        return ec;
      }
    }
  }

  if (error) {
    return error;
  }

  std::unique_ptr<storage::MergedHardState> row;
  if (merged) {
    const auto& db = flat ? paths.merged_raft_meta : paths.raft_meta;
    row = storage::OpenMergedHardState(db, key, error, storage::MergedStore::kExisting);
    if (error) {
      return error;
    }
  }

  if (external_log) {
    const auto status = external_log->type->gc_instance(external_log->parameter);
    if (!status.ok()) {
      return {status.error_code(), std::generic_category()};
    }
  }

  if (external_snapshot) {
    const auto status = external_snapshot->type->gc_instance(external_snapshot->parameter);
    if (!status.ok()) {
      return {status.error_code(), std::generic_category()};
    }
  }

  // Keep the vote until after the replica's log and snapshot are gone.
  for (const auto& removal : removals) {
    if (removal.path) {
      if (removal.staging) {
        if (auto ec = storage::RemoveAbandonedSnapshots(*removal.path)) {
          return ec;
        }

        std::filesystem::remove(*removal.path, error);
      } else {
        std::filesystem::remove_all(*removal.path, error);
      }

      if (error) {
        return error;
      }
    }

    if (auto ec = storage::SyncDirectory(removal.parent.Get())) {
      return ec;
    }
  }

  if (external_meta) {
    const auto status = external_meta->type->gc_instance(external_meta->parameter, key);
    return {status.error_code(), std::generic_category()};
  }

  return row ? row->Remove() : std::error_code{};
}

}  // namespace

int gc_raft_data(const GCOptions& options) {
  auto log = compat::legacy::LocalPath(options.log_uri);
  const auto external_log = log ? std::nullopt : compat::legacy::FindLogStorageExtension(options.log_uri);
  if (external_log) {
    log.emplace();
  }

  auto meta = compat::legacy::ParseMetaPaths(options.raft_meta_uri);
  const auto external_meta = meta ? std::nullopt : compat::legacy::FindMetaStorageExtension(options.raft_meta_uri);
  if (external_meta) {
    meta.emplace();
  }

  auto snapshot = options.snapshot_uri.empty() ? std::optional{std::filesystem::path{}}
                                               : compat::legacy::LocalPath(options.snapshot_uri);
  std::optional<SnapshotStorageExtension> external_snapshot;
  if (!snapshot) {
    external_snapshot = compat::legacy::FindStorageExtension(options.snapshot_uri, snapshot_storage_extension(), {"local"});
    if (external_snapshot) {
      snapshot = log && !log->empty() ? compat::legacy::SnapshotStagePath(*log) : std::filesystem::path{};
    }
  }

  if (!log || !meta || !snapshot) {
    errno = ENOTSUP;
    return -1;
  }

  const compat::StorageDirectories paths{.log = std::move(*log),
                                         .raft_meta = std::move(meta->primary),
                                         .snapshot = std::move(*snapshot),
                                         .merged_raft_meta = std::move(meta->mixed_db)};
  if (auto ec = RemoveReplica(paths, options.vgid, meta->uses_leveldb, external_log, external_meta, external_snapshot)) {
    errno = ec.value();
    return -1;
  }

  return 0;
}

}  // namespace braft
