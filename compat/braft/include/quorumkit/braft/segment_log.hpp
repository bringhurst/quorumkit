#ifndef QUORUMKIT_BRAFT_SEGMENT_LOG_HPP
#define QUORUMKIT_BRAFT_SEGMENT_LOG_HPP

#include <filesystem>
#include <memory>
#include <optional>
#include <span>

#include "quorumkit/braft/log_record.hpp"

namespace quorumkit::braft {

struct StoredLogRecord {
  int64_t term;
  EntryType type;
  std::string payload;
};

// Store log records in the braft segment format. The caller must stop braft
// before opening this directory and close the log before giving it to braft.
// Serialize all calls, including reads, when handing the log to a storage
// worker. Keep its directory in place while it is open.
class SegmentLog final {
 public:
  struct Options {
    std::size_t max_entry_bytes = 64 * 1024 * 1024;
    std::size_t segment_bytes = 8 * 1024 * 1024;
    Checksum checksum = Checksum::kCrc32c;

    // Allow an empty directory or just log_meta at first index one.
    bool require_empty = false;
  };

  // Recover the index from existing segments. Create log_meta for an empty
  // log. Repair a short record at the end of the open segment.
  [[nodiscard]] static std::unique_ptr<SegmentLog> Open(const std::filesystem::path& directory, Options options,
                                                        std::error_code& ec);
  ~SegmentLog();

  [[nodiscard]] int64_t FirstIndex() const;
  [[nodiscard]] int64_t LastIndex() const;
  [[nodiscard]] std::optional<int64_t> Term(int64_t index) const;
  [[nodiscard]] std::optional<EntryType> Type(int64_t index) const;

  // Count complete encoded records from FirstIndex() through index,
  // inclusive. FirstIndex() - 1 gives zero. Exclude a hidden prefix
  // in a crossing file. This measures logical bytes, not disk space.
  // A stopped log, an out-of-range index or overflow gives no count.
  [[nodiscard]] std::optional<uint64_t> BytesThrough(int64_t index) const;

  [[nodiscard]] std::error_code Read(int64_t index, StoredLogRecord& record) const;

  // Write a suffix and sync it before returning. The caller chooses the part
  // of the log to keep and must keep all committed entries. Keep LastIndex()
  // to append without truncating. The log stops on a write error. On reopen,
  // the old log may still extend beyond the cut. Once the cut reaches disk,
  // a prefix of the replacement records may also have survived.
  [[nodiscard]] std::error_code ReplaceSuffix(int64_t keep_through, std::span<const LogRecord> records);

  // The caller has already synced a snapshot through first_index - 1.
  [[nodiscard]] std::error_code CompactPrefix(int64_t first_index);

  // Discard the log and set the first index for subsequent writes.
  // Use only after saving a snapshot or when clearing a decommissioned log.
  [[nodiscard]] std::error_code Reset(int64_t first_index);

 private:
  struct Impl;
  explicit SegmentLog(std::unique_ptr<Impl> impl);

  std::unique_ptr<Impl> impl_;
};

}  // namespace quorumkit::braft

#endif
