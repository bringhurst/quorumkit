// Compare two committed logs. Keep enough evidence to show the first conflict.
#ifndef QUORUMKIT_HISTORY_HPP_
#define QUORUMKIT_HISTORY_HPP_

#include <cstdint>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "quorumkit/history.h"

namespace quorumkit::history {

// A string holds the exact bytes of one record, including any zero bytes.
// Keep both spans alive through CheckLog. Offsets count records from zero
// in this log. The trusted prior covers [0, base) after compaction.
struct Reading {
  uint64_t log;
  uint64_t reader;
  std::span<const std::string> records;
  uint64_t base = 0;
  std::span<const std::string> prior{};
};

struct Agreement {
  uint64_t length;
};

struct Conflict {
  uint64_t offset;
  uint64_t first;
  uint64_t second;
  std::string left;
  std::string right;
};

struct MissingPrefix {
  uint64_t reader;
  uint64_t length;
};

using Verdict = std::variant<Agreement, Conflict, MissingPrefix>;

namespace detail {

// Hold the C descriptors through the comparison. The caller owns the bytes.
class View {
 public:
  explicit View(Reading reading) : prior_(Records(reading.prior)), records_(Records(reading.records)) {
    input = {
        reading.log, reading.reader, reading.base, {prior_.data(), prior_.size()}, {records_.data(), records_.size()}};
  }

  View(const View&) = delete;
  View& operator=(const View&) = delete;

  quorumkit_log_reading input;

 private:
  static std::vector<quorumkit_log_record> Records(std::span<const std::string> input) {
    std::vector<quorumkit_log_record> result;
    result.reserve(input.size());
    for (const auto& record : input) {
      result.push_back({reinterpret_cast<const uint8_t*>(record.data()), record.size()});
    }

    return result;
  }

  std::vector<quorumkit_log_record> prior_;
  std::vector<quorumkit_log_record> records_;
};

// A mismatch can fall in a trusted prefix on just one side of the comparison.
inline const std::string& At(Reading reading, uint64_t offset) {
  return offset < reading.base ? reading.prior[offset] : reading.records[offset - reading.base];
}

}  // namespace detail

// The verdict owns its evidence. Agreement covers only the common prefix.
// A read barrier needs its own check. Reject readings of different logs.
inline Verdict CheckLog(Reading left, Reading right) {
  const detail::View a(left);
  const detail::View b(right);
  uint64_t offset;

  switch (quorumkit_check_log(&a.input, &b.input, &offset)) {
    case QUORUMKIT_LOG_AGREE:
      return Agreement{offset};
    case QUORUMKIT_LOG_CONFLICT:
      return Conflict{offset, left.reader, right.reader, detail::At(left, offset), detail::At(right, offset)};
    case QUORUMKIT_LOG_NEED_LEFT:
      return MissingPrefix{left.reader, offset};
    case QUORUMKIT_LOG_NEED_RIGHT:
      return MissingPrefix{right.reader, offset};
    case QUORUMKIT_LOG_INVALID:
      throw std::invalid_argument("Expected two readings of the same log");
    default:
      throw std::runtime_error("Could not start the Lean runtime");
  }
}

enum class Finding { Pass = 0, Conflict = 1, Incomplete = 2, Invalid = 3 };

struct HistoryReport {
  Finding finding;
  std::string message;
};

// Borrow the numbered recording for this call. The report keeps its own
// diagnostic so the host can reuse the input buffer on the next call.
inline HistoryReport CheckHistory(std::string_view input) {
  char message[256];
  const auto* data = reinterpret_cast<const uint8_t*>(input.data());
  switch (quorumkit_check_history(data, input.size(), message, sizeof(message))) {
    case QUORUMKIT_HISTORY_OK:
      return {Finding::Pass, message};
    case QUORUMKIT_HISTORY_CONFLICT:
      return {Finding::Conflict, message};
    case QUORUMKIT_HISTORY_INCOMPLETE:
      return {Finding::Incomplete, message};
    case QUORUMKIT_HISTORY_INVALID:
      return {Finding::Invalid, message};
    default:
      throw std::runtime_error(message);
  }
}

}  // namespace quorumkit::history

#endif
