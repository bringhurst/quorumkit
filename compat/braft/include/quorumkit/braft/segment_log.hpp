#ifndef QUORUMKIT_BRAFT_SEGMENT_LOG_HPP
#define QUORUMKIT_BRAFT_SEGMENT_LOG_HPP

#include <filesystem>
#include <memory>
#include <optional>

#include "quorumkit/braft/log_record.hpp"

namespace quorumkit::braft {

struct StoredLogRecord {
  int64_t term;
  EntryType type;
  std::string payload;
};

// Store log records in the braft segment format. The caller must stop braft
// before opening this directory and close the log before giving it to braft.
// Use the log on one thread. Keep its directory in place while it is open.
class SegmentLog final {
 public:
  struct Options {
    std::size_t max_entry_bytes = 64 * 1024 * 1024;
  };

  // Recover the index from existing segments. Create log_meta for an empty
  // log. Repair a short record at the end of the open segment.
  [[nodiscard]] static std::unique_ptr<SegmentLog> Open(const std::filesystem::path& directory, Options options,
                                                        std::error_code& ec);
  ~SegmentLog();

  [[nodiscard]] int64_t FirstIndex() const;
  [[nodiscard]] int64_t LastIndex() const;
  [[nodiscard]] std::optional<int64_t> Term(int64_t index) const;
  [[nodiscard]] std::error_code Read(int64_t index, StoredLogRecord& record) const;

 private:
  struct Impl;
  explicit SegmentLog(std::unique_ptr<Impl> impl);

  std::unique_ptr<Impl> impl_;
};

}  // namespace quorumkit::braft

#endif
