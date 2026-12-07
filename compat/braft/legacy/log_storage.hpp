#ifndef QUORUMKIT_BRAFT_LEGACY_LOG_STORAGE_HPP
#define QUORUMKIT_BRAFT_LEGACY_LOG_STORAGE_HPP

#include <braft/storage.h>

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>

#include "quorumkit/log_storage.hpp"

namespace quorumkit::braft::legacy {

struct LogStorageExtension {
  const ::braft::LogStorage* type;
  std::string parameter;
};

[[nodiscard]] std::optional<LogStorageExtension> FindLogStorageExtension(std::string_view uri);

[[nodiscard]] std::unique_ptr<LogStorage> OpenLegacyLog(std::unique_ptr<::braft::LogStorage> log,
                                                        std::size_t max_entry_bytes, std::error_code& ec);

}  // namespace quorumkit::braft::legacy

#endif
