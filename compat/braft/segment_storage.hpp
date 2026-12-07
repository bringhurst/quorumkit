#ifndef QUORUMKIT_BRAFT_SEGMENT_STORAGE_HPP
#define QUORUMKIT_BRAFT_SEGMENT_STORAGE_HPP

#include "quorumkit/braft/segment_log.hpp"
#include "quorumkit/log_storage.hpp"

namespace quorumkit::braft::detail {

[[nodiscard]] std::unique_ptr<LogStorage> OpenSegmentStorage(const std::filesystem::path& directory,
                                                             SegmentLog::Options options, std::error_code& ec);
[[nodiscard]] EntryKind ToEntryKind(EntryType type);
[[nodiscard]] EntryType ToEntryType(EntryKind kind);

}  // namespace quorumkit::braft::detail

#endif
