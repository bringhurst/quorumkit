#ifndef QUORUMKIT_BRAFT_SNAPSHOT_DOWNLOAD_HPP
#define QUORUMKIT_BRAFT_SNAPSHOT_DOWNLOAD_HPP

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>

#include "quorumkit/braft/message.hpp"
#include "quorumkit/braft/snapshot_manifest.hpp"

namespace quorumkit::braft {

struct RemoteSnapshotReader {
  std::string address;
  int64_t reader_id;
};

[[nodiscard]] std::error_code ParseSnapshotUri(std::string_view uri, RemoteSnapshotReader& reader);

struct SnapshotDownloadOptions {
  std::size_t chunk_bytes = 128 * 1024;
  uint64_t max_snapshot_bytes = uint64_t{1} << 40;
};

// Download on a worker. Fetch sends one get_file call and waits for its
// reply. The caller authenticates the peer and owns the RPC timeouts.
// Only the position and voter lists in expected are used.
class StagedSnapshot final {
 public:
  using Fetch = std::function<std::error_code(const RpcPacket& request, RpcPacket& response)>;

  [[nodiscard]] static std::unique_ptr<StagedSnapshot> Download(const std::filesystem::path& storage,
                                                                const SnapshotManifest& expected, int64_t reader_id,
                                                                SnapshotDownloadOptions options, const Fetch& fetch,
                                                                std::error_code& ec);
  ~StagedSnapshot();

  StagedSnapshot(const StagedSnapshot&) = delete;
  StagedSnapshot& operator=(const StagedSnapshot&) = delete;

  [[nodiscard]] const std::filesystem::path& Directory() const { return directory_; }
  [[nodiscard]] const SnapshotManifest& Manifest() const { return manifest_; }
  [[nodiscard]] bool Published() const { return published_; }

  // Call on the replica's thread after checking that the install is still
  // current. Only one owner may publish snapshots in a storage directory.
  // If syncing the parent fails after the rename, stop and recover from disk.
  [[nodiscard]] std::error_code Publish();

 private:
  StagedSnapshot(std::filesystem::path directory, SnapshotManifest manifest);

  std::filesystem::path directory_;
  SnapshotManifest manifest_;
  bool published_ = false;
};

}  // namespace quorumkit::braft

#endif
