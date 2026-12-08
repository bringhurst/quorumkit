#ifndef QUORUMKIT_BRAFT_LEGACY_META_STORAGE_HPP
#define QUORUMKIT_BRAFT_LEGACY_META_STORAGE_HPP

#include <braft/storage.h>

#include <filesystem>
#include <memory>
#include <system_error>

#include "quorumkit/braft/hard_state.hpp"
#include "storage_uri.hpp"

namespace quorumkit::braft::legacy {

using MetaStorageExtension = StorageExtension<::braft::RaftMetaStorage>;

[[nodiscard]] ::braft::RaftMetaStorage* CreateFlatMetadata(const std::filesystem::path& path);
[[nodiscard]] butil::Status DestroyFlatMetadata(const std::filesystem::path& path);

#ifdef QUORUMKIT_BRAFT_MERGED_META
struct MetaPaths;

[[nodiscard]] ::braft::RaftMetaStorage* CreateMixedMetadata(const MetaPaths& paths);
[[nodiscard]] butil::Status DestroyMixedMetadata(const MetaPaths& paths, const ::braft::VersionedGroupId& key);
[[nodiscard]] ::braft::RaftMetaStorage* CreateMergedMetadata(const std::filesystem::path& path);
[[nodiscard]] butil::Status DestroyMergedMetadata(const std::filesystem::path& path,
                                                  const ::braft::VersionedGroupId& key);
#endif

[[nodiscard]] std::optional<MetaStorageExtension> FindMetaStorageExtension(std::string_view uri);
[[nodiscard]] std::unique_ptr<HardStateStorage> OpenLegacyMeta(const MetaStorageExtension& extension,
                                                               const ::braft::VersionedGroupId& key,
                                                               std::error_code& ec);

}  // namespace quorumkit::braft::legacy

#endif
