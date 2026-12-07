#include <braft/storage.h>

#include <cerrno>

#include "storage_uri.hpp"

namespace braft {
namespace {

using quorumkit::braft::legacy::FindStorageExtension;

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

LogStorage* LogStorage::create(const std::string& uri) { return CreateStorage(uri, log_storage_extension()); }

butil::Status LogStorage::destroy(const std::string& uri) { return DestroyStorage(uri, log_storage_extension()); }

RaftMetaStorage* RaftMetaStorage::create(const std::string& uri) {
  return CreateStorage(uri, meta_storage_extension());
}

butil::Status RaftMetaStorage::destroy(const std::string& uri, const VersionedGroupId& vgid) {
  return DestroyStorage(uri, meta_storage_extension(), vgid);
}

SnapshotStorage* SnapshotStorage::create(const std::string& uri) {
  return CreateStorage(uri, snapshot_storage_extension());
}

butil::Status SnapshotStorage::destroy(const std::string& uri) {
  return DestroyStorage(uri, snapshot_storage_extension());
}

}  // namespace braft
