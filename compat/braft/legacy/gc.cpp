#include <braft/raft.h>
#include <fcntl.h>

#include <cerrno>
#include <utility>
#include <vector>

#include "../segment_storage.hpp"
#include "../snapshot_directories.hpp"
#include "local_path.hpp"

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

std::error_code RemoveLocalData(const compat::StorageDirectories& paths) {
  if (auto ec = storage::CheckStoragePaths(paths, storage::MissingDirectory::kAllow)) {
    return ec;
  }

  std::vector<storage::File> locks;
  const auto root = compat::legacy::StandardStorageRoot(paths.log, paths.raft_meta, paths.snapshot);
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
  for (const auto* path : {&paths.log, &paths.raft_meta, &paths.snapshot}) {
    if (auto ec = PrepareRemoval(*path, locks, removals)) {
      return ec;
    }
  }

  if (auto ec = storage::CheckFlatMetadata(paths.raft_meta)) {
    return ec;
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

  return {};
}

}  // namespace

int gc_raft_data(const GCOptions& options) {
  auto log = compat::legacy::LocalPath(options.log_uri);
  auto meta = compat::legacy::LocalPath(options.raft_meta_uri);
  auto snapshot = options.snapshot_uri.empty() ? std::optional{std::filesystem::path{}}
                                               : compat::legacy::LocalPath(options.snapshot_uri);
  if (!log || !meta || !snapshot) {
    errno = ENOTSUP;
    return -1;
  }

  if (auto ec =
          RemoveLocalData({.log = std::move(*log), .raft_meta = std::move(*meta), .snapshot = std::move(*snapshot)})) {
    errno = ec.value();
    return -1;
  }

  return 0;
}

}  // namespace braft
