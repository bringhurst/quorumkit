#ifndef QUORUMKIT_BRAFT_LEGACY_META_STORAGE_HPP
#define QUORUMKIT_BRAFT_LEGACY_META_STORAGE_HPP

#include <braft/storage.h>

#include <memory>
#include <system_error>

#include "quorumkit/braft/hard_state.hpp"
#include "storage_uri.hpp"

namespace quorumkit::braft::legacy {

[[nodiscard]] std::unique_ptr<HardStateStorage> OpenLegacyMeta(
    const StorageExtension<::braft::RaftMetaStorage>& extension, const ::braft::VersionedGroupId& key,
    std::error_code& ec);

}  // namespace quorumkit::braft::legacy

#endif
