#ifndef QUORUMKIT_BRAFT_SNAPSHOT_FILES_HPP
#define QUORUMKIT_BRAFT_SNAPSHOT_FILES_HPP

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <string_view>

#include "quorumkit/braft/message.hpp"
#include "quorumkit/braft/snapshot_manifest.hpp"
#include "quorumkit/braft/snapshot_rate_limit.hpp"

namespace quorumkit::braft {

// One completed pass. Count regular files, including each manifest.
// A hard link counts once per name. Remaining bytes measure file lengths
// in skipped generations. The filesystem owns the physical block count.
struct SnapshotPrune {
  int64_t active_index = 0;
  uint64_t removed_files = 0;
  uint64_t busy_generations = 0;
  uint64_t remaining_bytes = 0;
};

// Remove snapshots older than the active snapshot. The caller must have
// restored or captured that snapshot and must hold the replica directory lock.
// Skip directories in use by SnapshotFiles readers. Other readers must be
// stopped before pruning. On success, check busy_generations before
// considering the pass complete. An error leaves the report untouched.
[[nodiscard]] std::error_code PruneSnapshots(const std::filesystem::path& storage, int64_t active_index,
                                             SnapshotPrune* report = nullptr);

// Serve one published snapshot through braft's get_file method. The caller
// assigns the reader ID. PruneSnapshots keeps the directory while the reader
// is open. GetFile can run on concurrent transport workers.
class SnapshotFiles final {
 public:
  struct Options {
    int64_t reader_id;
    std::size_t max_chunk_bytes = 1024 * 1024;
    std::shared_ptr<const SnapshotRateLimit> rate_limit{};
  };

  // Open a file for one RPC. Own the file in the callback until the RPC
  // finishes. Use size and read for files with a known length. The read
  // fills the span or returns an error.
  struct Payload {
    uint64_t size = 0;
    std::function<std::error_code(uint64_t offset, std::span<char> bytes)> read{};

    // Use this alone for files whose length becomes known during the read.
    // Set the number of bytes written and whether the file ended. A zero
    // byte success must end the file. A retry can use the same offset.
    std::function<std::error_code(uint64_t offset, std::span<char> bytes, std::size_t& read, bool& eof)> read_some{};
  };

  using OpenPayload = std::function<std::error_code(std::string_view name, Payload& file)>;

  [[nodiscard]] static std::unique_ptr<SnapshotFiles> Open(const std::filesystem::path& directory, Options options,
                                                           std::error_code& ec);

  // Keep the whole image available until the reader is released. The
  // callback can run concurrently. It receives only names in the manifest.
  [[nodiscard]] static std::unique_ptr<SnapshotFiles> Open(const SnapshotManifest& manifest, OpenPayload open,
                                                           Options options, std::error_code& ec);
  ~SnapshotFiles();

  [[nodiscard]] std::error_code GetFile(const RpcPacket& request, RpcPacket& response) const;

 private:
  struct Impl;
  explicit SnapshotFiles(std::unique_ptr<Impl> impl);

  std::unique_ptr<Impl> impl_;
};

}  // namespace quorumkit::braft

#endif
