#ifndef QUORUMKIT_BRAFT_SEGMENT_STORAGE_HPP
#define QUORUMKIT_BRAFT_SEGMENT_STORAGE_HPP

#include "quorumkit/braft/follower_receiver.hpp"
#include "quorumkit/storage.hpp"

namespace quorumkit::braft::detail {

[[nodiscard]] StorageDirectories StoragePaths(const FollowerOptions& options);
[[nodiscard]] std::error_code CheckStoragePaths(const StorageDirectories& paths);
[[nodiscard]] std::unique_ptr<Storage> OpenStorage(const StorageDirectories& paths, const FollowerOptions& options,
                                                   std::error_code& ec);
[[nodiscard]] EntryKind ToEntryKind(EntryType type);
[[nodiscard]] EntryType ToEntryType(EntryKind kind);
[[nodiscard]] std::error_code ToStoredRecord(LogEntry entry, StoredLogRecord& record);

}  // namespace quorumkit::braft::detail

#endif
