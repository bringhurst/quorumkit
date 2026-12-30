#ifndef QUORUMKIT_BRAFT_SNAPSHOT_CHUNKS_HPP
#define QUORUMKIT_BRAFT_SNAPSHOT_CHUNKS_HPP

#include "quorumkit/braft/file_pieces.hpp"
#include "quorumkit/braft/snapshot_download.hpp"

namespace quorumkit::braft::detail {

// Read from one remote reader. Only the transport handles retry delays.
// The stream passes data pieces and reports the logical size, including holes.
class SnapshotChunks final {
 public:
  using Write = std::function<std::error_code(FilePiece)>;

  SnapshotChunks(int64_t reader_id, const SnapshotDownloadOptions& options, const StagedSnapshot::Fetch& fetch,
                 const StagedSnapshot::WaitForRetry& retry, bool read_partly = true)
      : reader_id_(reader_id), options_(options), fetch_(fetch), retry_(retry), read_partly_(read_partly) {}

  struct Position {
    uint64_t offset = 0;
    bool eof = false;
  };

  [[nodiscard]] std::error_code ReadManifest(SnapshotManifest& manifest) const;
  // Advance by the logical range, including holes. Write borrows each
  // piece for one call. A failed range leaves the position unchanged.
  [[nodiscard]] std::error_code ReadRange(const std::string& name, uint64_t limit, const Write& write,
                                          Position& position) const;
  [[nodiscard]] std::error_code ReadFile(const std::string& name, uint64_t limit, const Write& write,
                                         uint64_t& size) const;

 private:
  struct Chunk {
    RpcPacket packet;
    uint64_t size = 0;
    bool eof = false;
  };

  [[nodiscard]] std::error_code Read(const std::string& name, uint64_t offset, Chunk& chunk) const;
  [[nodiscard]] std::error_code ReadOnce(const std::string& name, uint64_t offset, Chunk& chunk) const;

  int64_t reader_id_;
  const SnapshotDownloadOptions& options_;
  const StagedSnapshot::Fetch& fetch_;
  const StagedSnapshot::WaitForRetry& retry_;
  bool read_partly_;
};

}  // namespace quorumkit::braft::detail

#endif
