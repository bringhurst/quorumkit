#ifndef QUORUMKIT_BRAFT_SEGMENT_RECORDS_HPP
#define QUORUMKIT_BRAFT_SEGMENT_RECORDS_HPP

#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

#include "quorumkit/braft/segment_log.hpp"

namespace quorumkit::braft::detail {

struct RecordLocation {
  off_t offset;
  int64_t term;
  EntryType type;
};

std::string OpenSegmentName(int64_t first);
std::string ClosedSegmentName(int64_t first, int64_t last);
std::error_code ReadSegmentSize(int fd, off_t& size);
std::error_code ReadSegmentRecord(int fd, off_t bytes, std::size_t max_entry_bytes, off_t& offset,
                                  StoredLogRecord& record);

// Index the complete records. Only an open segment may end with a short
// record. The caller chooses whether to trim the file after the scan.
std::error_code ScanSegmentRecords(int fd, int64_t first, std::optional<int64_t> closed_last,
                                   std::size_t max_entry_bytes, std::vector<RecordLocation>& records, off_t& bytes);

// Which files can recovery remove? Count only segment files. The first
// and last indexes include the records at those positions. Empty logs
// have last = first - 1 and no first or last term.
struct LogInventory {
  uint64_t first = 0;
  uint64_t last = 0;
  std::optional<uint64_t> first_term;
  std::optional<uint64_t> last_term;
  std::optional<uint64_t> cut_term;
  uint64_t live_bytes = 0;
  uint64_t overlap_bytes = 0;  // Hidden prefix in a file with live entries.
  uint64_t tail_bytes = 0;     // Incomplete record in the live open file.
  uint64_t obsolete_bytes = 0;
  uint64_t obsolete_files = 0;
  uint64_t allocated_bytes = 0;  // Blocks reported by stat, including obsolete files.
};

// The caller holds the directory stable. Read the term at cut only
// when it still belongs to the live log. Leave all files untouched.
[[nodiscard]] std::error_code InspectSegments(const std::filesystem::path& path, int directory,
                                              std::size_t max_entry_bytes, uint64_t cut, LogInventory& out);

// Read the last complete index without repairing a torn tail. The caller
// holds the lock on directory, the open descriptor for path.
[[nodiscard]] std::error_code InspectLog(const std::filesystem::path& path, int directory, std::size_t max_entry_bytes,
                                         uint64_t& last);

}  // namespace quorumkit::braft::detail

#endif
