#ifndef QUORUMKIT_BRAFT_SNAPSHOT_FILES_HPP
#define QUORUMKIT_BRAFT_SNAPSHOT_FILES_HPP

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>

#include "quorumkit/braft/message.hpp"

namespace quorumkit::braft {

// Serve one published snapshot through braft's get_file method. The caller
// assigns the reader ID and keeps the snapshot files in place for the life of
// the reader. GetFile can run on concurrent transport workers.
class SnapshotFiles final {
 public:
  struct Options {
    int64_t reader_id;
    std::size_t max_chunk_bytes = 1024 * 1024;
  };

  [[nodiscard]] static std::unique_ptr<SnapshotFiles> Open(const std::filesystem::path& directory, Options options,
                                                           std::error_code& ec);
  ~SnapshotFiles();

  [[nodiscard]] std::error_code GetFile(const RpcPacket& request, RpcPacket& response) const;

 private:
  struct Impl;
  explicit SnapshotFiles(std::unique_ptr<Impl> impl);

  std::unique_ptr<Impl> impl_;
};

}  // namespace quorumkit::braft

#endif
