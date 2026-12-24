#ifndef QUORUMKIT_BRAFT_SNAPSHOT_MANIFEST_HPP
#define QUORUMKIT_BRAFT_SNAPSHOT_MANIFEST_HPP

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace quorumkit::braft {

enum class FileSource { kLocal = 0, kReference = 1 };

struct SnapshotFile {
  std::string name;
  std::optional<std::string> user_meta;
  std::optional<FileSource> source;
  std::optional<std::string> checksum;
};

struct SnapshotManifest {
  int64_t index;
  int64_t term;
  std::vector<std::string> peers;
  std::vector<std::string> old_peers;
  std::vector<SnapshotFile> files;
};

struct PublishedSnapshot {
  std::filesystem::path directory;
  SnapshotManifest manifest;
};

// Compare the position and voter sets. File metadata is not compared.
[[nodiscard]] bool SameSnapshotMetadata(const SnapshotManifest& first, const SnapshotManifest& second);

inline constexpr std::size_t kMaxSnapshotManifestBytes = 16 * 1024 * 1024;

// Even empty files need inodes. For transfers, count each parent directory
// once and include the filename in the path depth.
inline constexpr std::size_t kMaxSnapshotFiles = 4096;
inline constexpr std::size_t kMaxSnapshotDirectories = 4096;
inline constexpr std::size_t kMaxSnapshotPathComponents = 64;
inline constexpr std::size_t kMaxSnapshotNameBytes = 4 * 1024 * 1024;

// The file service sends this protobuf without the disk length prefix.
[[nodiscard]] std::error_code EncodeRemoteSnapshotManifest(const SnapshotManifest& manifest, std::string& payload);
[[nodiscard]] std::error_code DecodeRemoteSnapshotManifest(std::string_view payload, SnapshotManifest& manifest);

[[nodiscard]] std::error_code LoadSnapshotManifest(const std::filesystem::path& directory, SnapshotManifest& manifest);

// Write and sync __raft_snapshot_meta. The caller writes and syncs the
// application files and publishes the snapshot directory separately.
[[nodiscard]] std::error_code SaveSnapshotManifest(const std::filesystem::path& directory,
                                                   const SnapshotManifest& manifest);

// Find the highest published snapshot_* directory. The staging directory
// and older snapshots stay in place. The output is unchanged on error.
[[nodiscard]] std::error_code LoadLatestSnapshot(const std::filesystem::path& storage,
                                                 std::optional<PublishedSnapshot>& snapshot);

}  // namespace quorumkit::braft

#endif
