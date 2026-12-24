#ifndef QUORUMKIT_BRAFT_LEGACY_LOG_STORAGE_HPP
#define QUORUMKIT_BRAFT_LEGACY_LOG_STORAGE_HPP

#include <braft/storage.h>

#include <cstddef>
#include <filesystem>
#include <memory>
#include <system_error>

#include "quorumkit/raft/log_storage.hpp"
#include "storage_uri.hpp"

namespace quorumkit::braft::legacy {

using LogStorageExtension = StorageExtension<::braft::LogStorage>;

[[nodiscard]] ::braft::LogStorage* CreateLocalLog(const std::filesystem::path& path);
[[nodiscard]] butil::Status DestroyLocalLog(const std::filesystem::path& path);

[[nodiscard]] inline std::optional<LogStorageExtension> FindLogStorageExtension(std::string_view uri) {
  return FindStorageExtension(uri, ::braft::log_storage_extension(), {"local"});
}

[[nodiscard]] std::unique_ptr<raft::LogStorage> OpenLegacyLog(std::shared_ptr<::braft::LogStorage> log,
                                                              std::size_t max_entry_bytes, std::error_code& ec);
[[nodiscard]] std::unique_ptr<raft::LogStorage> OpenLegacyLog(const LogStorageExtension& extension,
                                                              std::size_t max_entry_bytes, std::error_code& ec);

}  // namespace quorumkit::braft::legacy

#endif
