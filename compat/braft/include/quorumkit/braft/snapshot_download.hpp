#ifndef QUORUMKIT_BRAFT_SNAPSHOT_DOWNLOAD_HPP
#define QUORUMKIT_BRAFT_SNAPSHOT_DOWNLOAD_HPP

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>

#include "quorumkit/braft/message.hpp"
#include "quorumkit/braft/snapshot_manifest.hpp"
#include "quorumkit/braft/snapshot_rate_limit.hpp"

namespace quorumkit::braft {
namespace detail {
class SnapshotCursor;
}

struct RemoteSnapshotReader {
  std::string address;
  int64_t reader_id;
};

[[nodiscard]] std::error_code ParseSnapshotUri(std::string_view uri, RemoteSnapshotReader& reader);

using AuthorizeSnapshotSource =
    std::function<bool(std::string_view group, std::string_view sender, std::string_view address)>;

struct SnapshotDownloadOptions {
  std::size_t chunk_bytes = 128 * 1024;
  uint64_t max_snapshot_bytes = uint64_t{1} << 40;
  std::shared_ptr<const SnapshotRateLimit> rate_limit{};

  // Reuse immutable files from the latest local snapshot when name and
  // application checksum match. Reused bytes count toward max_snapshot_bytes.
  bool reuse_local_files = false;
};

// Only kPublished proves that the new name survived a directory sync.
// On kUncertain stop and reopen the store before choosing either image.
enum class SnapshotPublication { kUnchanged, kUncertain, kPublished };

// Own a private directory until publication. Downloads can run on a worker.
// Fetch sends one get_file call and waits for its reply. The caller
// authenticates the peer and owns RPC timeouts.
class StagedSnapshot final {
 public:
  using Fetch = std::function<std::error_code(const RpcPacket& request, RpcPacket& response)>;

  // Called on EAGAIN from a local byte budget or a remote reader. Wait and
  // return success to retry the same offset. Return an error to stop.
  // The duration is measured from the first attempt at this offset.
  using WaitForRetry = std::function<std::error_code(std::chrono::steady_clock::duration elapsed)>;
  using Capture = std::function<std::error_code(const std::filesystem::path&, std::vector<SnapshotFile>&)>;

  // Write the application state into the given directory. List every file
  // and close it before returning. Only regular files and directories are
  // allowed. The caller does not need to sync them.
  [[nodiscard]] static std::unique_ptr<StagedSnapshot> CaptureLocal(const std::filesystem::path& storage,
                                                                    SnapshotManifest metadata, const Capture& capture,
                                                                    std::error_code& ec);

  // Open a private directory for a writer that adds its manifest later.
  // Close all payload files before sealing. Discard the stage on error.
  [[nodiscard]] static std::unique_ptr<StagedSnapshot> BeginLocal(const std::filesystem::path& storage,
                                                                  std::error_code& ec);
  [[nodiscard]] std::error_code SealLocal(SnapshotManifest manifest);

  // Only the position and voter lists in expected are used.
  [[nodiscard]] static std::unique_ptr<StagedSnapshot> Download(const std::filesystem::path& storage,
                                                                const SnapshotManifest& expected, int64_t reader_id,
                                                                SnapshotDownloadOptions options, const Fetch& fetch,
                                                                std::error_code& ec, const WaitForRetry& retry = {});

  // Import a snapshot from a reader the caller selected. Take its metadata
  // from the downloaded manifest. Raft installs use the overload above.
  [[nodiscard]] static std::unique_ptr<StagedSnapshot> Download(const std::filesystem::path& storage, int64_t reader_id,
                                                                SnapshotDownloadOptions options, const Fetch& fetch,
                                                                std::error_code& ec, const WaitForRetry& retry = {});
  ~StagedSnapshot();

  StagedSnapshot(const StagedSnapshot&) = delete;
  StagedSnapshot& operator=(const StagedSnapshot&) = delete;

  [[nodiscard]] const std::filesystem::path& Directory() const { return directory_; }
  [[nodiscard]] const SnapshotManifest& Manifest() const { return manifest_; }
  [[nodiscard]] SnapshotPublication Publication() const {
    if (state_ == State::kUncertain) return SnapshotPublication::kUncertain;
    if (state_ == State::kPublished) return SnapshotPublication::kPublished;
    return SnapshotPublication::kUnchanged;
  }

  // Call on the replica's thread after checking that the install is still
  // current. Only one owner may publish snapshots in a storage directory.
  // After a rename I/O error or a failed parent sync, Directory() cannot
  // identify a durable snapshot. Recover from disk before any reuse.
  [[nodiscard]] std::error_code Publish();

 private:
  friend class detail::SnapshotCursor;
  enum class State { kWriting, kFailed, kReady, kUncertain, kPublished };

  explicit StagedSnapshot(std::filesystem::path directory);
  static std::unique_ptr<StagedSnapshot> Download(const std::filesystem::path& storage,
                                                  const SnapshotManifest* expected, int64_t reader_id,
                                                  SnapshotDownloadOptions options, const Fetch& fetch,
                                                  std::error_code& ec, const WaitForRetry& retry);

  std::filesystem::path directory_;
  SnapshotManifest manifest_{};
  State state_ = State::kWriting;
};

}  // namespace quorumkit::braft

#endif
