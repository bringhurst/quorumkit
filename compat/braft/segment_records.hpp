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

// Read the last complete index without repairing a torn tail. The caller
// holds the lock on directory, the open descriptor for path.
[[nodiscard]] std::error_code InspectLog(const std::filesystem::path& path, int directory, std::size_t max_entry_bytes,
                                         uint64_t& last);

}  // namespace quorumkit::braft::detail

#endif
