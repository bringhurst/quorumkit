#include <braft/raft.h>
#include <fcntl.h>

#include <cerrno>
#include <utility>
#include <vector>

#include "../merged_hard_state.hpp"
#include "../segment_storage.hpp"
#include "../snapshot_directories.hpp"
#include "metadata_paths.hpp"

namespace braft {
namespace {

namespace compat = quorumkit::braft;
namespace storage = compat::detail;

struct Removal {
  std::optional<std::filesystem::path> path;
  storage::File parent;
};

std::error_code PrepareRemoval(const std::filesystem::path& path, std::vector<storage::File>& locks,
                               std::vector<Removal>& removals) {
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
  removals.push_back({.path = exists ? std::optional{path} : std::nullopt, .parent = std::move(directory)});
  return {};
}

std::error_code RemoveReplica(const compat::StorageDirectories& paths, const std::string* merged_key) {
  if (auto ec = storage::CheckStoragePaths(paths, storage::MissingDirectory::kAllow)) {
    return ec;
  }

  const bool flat = !merged_key || !paths.merged_raft_meta.empty();
  const auto local_meta = flat ? paths.raft_meta : std::filesystem::path{};
  std::vector<storage::File> locks;
  const auto root =
      merged_key ? std::filesystem::path{} : compat::legacy::StandardStorageRoot(paths.log, local_meta, paths.snapshot);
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
  for (const auto* path : {&paths.log, &paths.snapshot, &local_meta}) {
    if (auto ec = PrepareRemoval(*path, locks, removals)) {
      return ec;
    }
  }

  if (flat) {
    if (auto ec = storage::CheckFlatMetadata(local_meta)) {
      return ec;
    }
  }

  if (!paths.snapshot.empty() && std::filesystem::exists(paths.snapshot, error)) {
    storage::SnapshotDirectories snapshots;
    if (auto ec = storage::ListSnapshots(paths.snapshot, snapshots)) {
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
  if (merged_key) {
    const auto& db = flat ? paths.merged_raft_meta : paths.raft_meta;
    row = storage::OpenMergedHardState(db, *merged_key, error, storage::MergedStore::kExisting);
    if (error) {
      return error;
    }
  }

  // Keep the vote until after the replica's log and snapshot are gone.
  for (const auto& removal : removals) {
    if (removal.path) {
      std::filesystem::remove_all(*removal.path, error);
      if (error) {
        return error;
      }
    }

    if (auto ec = storage::SyncDirectory(removal.parent.Get())) {
      return ec;
    }
  }

  return row ? row->Remove() : std::error_code{};
}

}  // namespace

int gc_raft_data(const GCOptions& options) {
  auto log = compat::legacy::LocalPath(options.log_uri);
  auto meta = compat::legacy::ParseMetaPaths(options.raft_meta_uri);
  auto snapshot = options.snapshot_uri.empty() ? std::optional{std::filesystem::path{}}
                                               : compat::legacy::LocalPath(options.snapshot_uri);
  if (!log || !meta || !snapshot) {
    errno = ENOTSUP;
    return -1;
  }

  const compat::StorageDirectories paths{.log = std::move(*log),
                                         .raft_meta = std::move(meta->primary),
                                         .snapshot = std::move(*snapshot),
                                         .merged_raft_meta = std::move(meta->mixed_db)};
  if (auto ec = RemoveReplica(paths, meta->uses_leveldb ? &options.vgid : nullptr)) {
    errno = ec.value();
    return -1;
  }

  return 0;
}

}  // namespace braft
