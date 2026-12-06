#ifndef QUORUMKIT_BRAFT_RECORD_FORMAT_HPP
#define QUORUMKIT_BRAFT_RECORD_FORMAT_HPP

#include "quorumkit/braft/log_record.hpp"

namespace quorumkit::braft::detail {

constexpr std::size_t kRecordHeaderSize = 24;

struct RecordHeader {
  int64_t term;
  EntryType type;
  Checksum checksum;
  uint32_t length;
  uint32_t data_checksum;
};

std::error_code DecodeRecordHeader(std::string_view bytes, RecordHeader& header);
bool PayloadMatches(const RecordHeader& header, std::string_view payload);
bool ValidLogRecord(LogRecord record, Checksum checksum);

}  // namespace quorumkit::braft::detail

#endif
