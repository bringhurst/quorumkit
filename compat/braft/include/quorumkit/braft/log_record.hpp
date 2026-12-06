#ifndef QUORUMKIT_BRAFT_LOG_RECORD_HPP
#define QUORUMKIT_BRAFT_LOG_RECORD_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <system_error>

namespace quorumkit::braft {

enum class EntryType : uint8_t { kNoOp = 1, kData = 2, kConfiguration = 3 };
enum class Checksum : uint8_t { kMurmur3 = 0, kCrc32c = 1 };

struct LogRecord {
  int64_t term;
  EntryType type;
  std::string_view payload;
};

// Decode the first record in bytes. The payload aliases bytes. A short
// header or payload returns no_message. Corruption returns illegal_byte_sequence.
// On error the outputs are unchanged.
[[nodiscard]] std::error_code DecodeLogRecord(std::string_view bytes, LogRecord& record, std::size_t& consumed);

// Replace bytes with one record on success.
[[nodiscard]] std::error_code EncodeLogRecord(LogRecord record, Checksum checksum, std::string& bytes);

}  // namespace quorumkit::braft

#endif
