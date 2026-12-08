#include <braft/storage.h>

#include <cerrno>

#include "local_path.hpp"
#include "log_storage.hpp"
#include "meta_storage.hpp"
#include "metadata_paths.hpp"
#include "snapshot.hpp"
#include "storage_uri.hpp"

namespace braft {
namespace {

namespace compat = quorumkit::braft::legacy;

using compat::FindStorageExtension;

template <typename Storage>
Storage* CreateStorage(const std::string& uri, brpc::Extension<const Storage>* registry) {
  const auto extension = FindStorageExtension(uri, registry, {});
  return extension ? extension->type->new_instance(extension->parameter) : nullptr;
}

template <typename Storage, typename... Args>
butil::Status DestroyStorage(const std::string& uri, brpc::Extension<const Storage>* registry, const Args&... args) {
  const auto extension = FindStorageExtension(uri, registry, {});
  if (!extension) {
    return {EINVAL, "Invalid or unregistered storage URI"};
  }

  return extension->type->gc_instance(extension->parameter, args...);
}

}  // namespace

LogStorage* LogStorage::create(const std::string& uri) {
  if (const auto path = compat::LocalPath(uri)) {
#ifdef QUORUMKIT_BRAFT_LOG_ENTRIES
    return compat::CreateLocalLog(*path);
#else
    errno = EOPNOTSUPP;
    return nullptr;
#endif
  }

  return CreateStorage(uri, log_storage_extension());
}

butil::Status LogStorage::destroy(const std::string& uri) {
  if (const auto path = compat::LocalPath(uri)) {
#ifdef QUORUMKIT_BRAFT_LOG_ENTRIES
    return compat::DestroyLocalLog(*path);
#else
    return {EOPNOTSUPP, "Local log factory requires braft log entry support"};
#endif
  }

  return DestroyStorage(uri, log_storage_extension());
}

RaftMetaStorage* RaftMetaStorage::create(const std::string& uri) {
  if (auto path = compat::LocalPath(uri)) {
    return compat::CreateFlatMetadata(*path);
  }

#ifdef QUORUMKIT_BRAFT_MERGED_META
  if (const auto paths = compat::ParseMetaPaths(uri); paths && paths->uses_leveldb) {
    return paths->mixed_db.empty() ? compat::CreateMergedMetadata(paths->primary) : compat::CreateMixedMetadata(*paths);
  }
#endif

  const auto extension = compat::FindMetaStorageExtension(uri);
  return extension ? extension->type->new_instance(extension->parameter) : nullptr;
}

butil::Status RaftMetaStorage::destroy(const std::string& uri, const VersionedGroupId& vgid) {
  if (auto path = compat::LocalPath(uri)) {
    return compat::DestroyFlatMetadata(*path);
  }

#ifdef QUORUMKIT_BRAFT_MERGED_META
  if (const auto paths = compat::ParseMetaPaths(uri); paths && paths->uses_leveldb) {
    return paths->mixed_db.empty() ? compat::DestroyMergedMetadata(paths->primary, vgid)
                                   : compat::DestroyMixedMetadata(*paths, vgid);
  }
#endif

  const auto extension = compat::FindMetaStorageExtension(uri);
  return extension ? extension->type->gc_instance(extension->parameter, vgid)
                   : butil::Status{EINVAL, "Invalid or unregistered storage URI"};
}

SnapshotStorage* SnapshotStorage::create(const std::string& uri) {
  if (const auto path = compat::LocalPath(uri)) {
#ifdef QUORUMKIT_BRAFT_CPP_SNAPSHOTS
    return compat::CreateLocalSnapshotStorage(*path);
#else
    errno = EOPNOTSUPP;
    return nullptr;
#endif
  }

  return CreateStorage(uri, snapshot_storage_extension());
}

butil::Status SnapshotStorage::destroy(const std::string& uri) {
  if (const auto path = compat::LocalPath(uri)) {
#ifdef QUORUMKIT_BRAFT_CPP_SNAPSHOTS
    return compat::DestroyLocalSnapshotStorage(*path);
#else
    return {EOPNOTSUPP, "Local snapshot factory requires braft snapshot protos"};
#endif
  }

  return DestroyStorage(uri, snapshot_storage_extension());
}

}  // namespace braft
