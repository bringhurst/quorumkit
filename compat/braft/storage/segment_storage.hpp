#ifndef QUORUMKIT_BRAFT_SEGMENT_STORAGE_HPP
#define QUORUMKIT_BRAFT_SEGMENT_STORAGE_HPP

#include <vector>

#include "file.hpp"
#include "quorumkit/braft/follower_receiver.hpp"
#include "quorumkit/raft/storage.hpp"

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

// Inspect a closed peer with a flat vote file. PrepareStorage already
// holds the root and metadata locks. Keep the log lock until retirement.
[[nodiscard]] std::error_code InspectPeer(const FollowerOptions& options, std::vector<File>& locks, uint64_t& term,
                                          uint64_t& last);

enum class SharedMetadataStart { kRecover, kBootstrap };

[[nodiscard]] std::unique_ptr<raft::Storage> OpenStorage(const StorageDirectories& paths,
                                                         const FollowerOptions& options, std::error_code& ec,
                                                         SharedMetadataStart start = SharedMetadataStart::kRecover);
[[nodiscard]] std::error_code ToStoredRecord(raft::LogEntry entry, StoredLogRecord& record);

}  // namespace quorumkit::braft::detail

#endif
