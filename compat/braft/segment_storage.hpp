#ifndef QUORUMKIT_BRAFT_SEGMENT_STORAGE_HPP
#define QUORUMKIT_BRAFT_SEGMENT_STORAGE_HPP

#include <vector>

#include "file.hpp"
#include "quorumkit/braft/follower_receiver.hpp"
#include "quorumkit/storage.hpp"

namespace quorumkit::braft::detail {

[[nodiscard]] StorageDirectories StoragePaths(const FollowerOptions& options);
enum class MissingDirectory { kReject, kAllow, kAllowSnapshot };

struct ExternalStorage {
  bool log = false;
  bool hard_state = false;
};

[[nodiscard]] std::error_code CheckStoragePaths(const StorageDirectories& paths,
                                                MissingDirectory missing = MissingDirectory::kReject,
                                                ExternalStorage external = {});
[[nodiscard]] std::error_code CheckReplicaStoragePaths(const FollowerOptions& options, const StorageDirectories& paths,
                                                       MissingDirectory missing = MissingDirectory::kReject);
[[nodiscard]] std::error_code LockDirectory(const std::filesystem::path& path, std::vector<File>& locks);
[[nodiscard]] std::error_code CheckFlatMetadata(const std::filesystem::path& directory);
[[nodiscard]] std::error_code PrepareStorage(const FollowerOptions& options, const StorageDirectories& paths,
                                             std::vector<File>& locks, bool create_snapshot = false);
enum class SharedMetadataStart { kRecover, kBootstrap };

[[nodiscard]] std::unique_ptr<Storage> OpenStorage(const StorageDirectories& paths, const FollowerOptions& options,
                                                   std::error_code& ec,
                                                   SharedMetadataStart start = SharedMetadataStart::kRecover);
[[nodiscard]] EntryKind ToEntryKind(EntryType type);
[[nodiscard]] EntryType ToEntryType(EntryKind kind);
[[nodiscard]] std::error_code ToStoredRecord(LogEntry entry, StoredLogRecord& record);

}  // namespace quorumkit::braft::detail

#endif
