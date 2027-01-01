#ifndef QUORUMKIT_RAFT_LOG_STORAGE_HPP
#define QUORUMKIT_RAFT_LOG_STORAGE_HPP

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>

#include "quorumkit/raft/types.hpp"

namespace quorumkit::raft {

enum class EntryKind { kNoOp, kData, kConfiguration };

struct LogEntry {
  uint64_t term = 0;
  EntryKind kind = EntryKind::kNoOp;
  std::string data;
  VoterConfiguration voters;
};

struct LogEntryView {
  uint64_t term;
  EntryKind kind;
  std::string_view data{};
  std::span<const std::string> voters{};
  std::span<const std::string> old_voters{};
};

// A replica serializes its log calls. An async append may write on a
// storage worker. The driver waits for it before making any other calls.
// Indexes start at one.
// An empty log has LastIndex() equal to FirstIndex() minus one.
// Open and sync recovered entries before handing the log to a replica.
class LogStorage {
 public:
  virtual ~LogStorage() = default;

  [[nodiscard]] virtual uint64_t FirstIndex() const = 0;
  [[nodiscard]] virtual uint64_t LastIndex() const = 0;
  [[nodiscard]] virtual std::optional<uint64_t> Term(uint64_t index) const = 0;
  [[nodiscard]] virtual std::optional<EntryKind> Kind(uint64_t index) const = 0;
  [[nodiscard]] virtual std::error_code Read(uint64_t index, LogEntry& entry) const = 0;

  // Optional indexed measurement for local snapshot policy. Count encoded
  // records from FirstIndex() through index, including both endpoints.
  // FirstIndex() - 1 names the empty prefix. Return no value when the
  // count is unavailable. Never scan the records or issue I/O here.
  [[nodiscard]] virtual std::optional<uint64_t> BytesThrough(uint64_t) const { return std::nullopt; }

  // Check the entry against the store's format and size limits without writing.
  [[nodiscard]] virtual std::error_code Validate(LogEntryView entry) const = 0;

  // Sync the new suffix before returning success. The caller chooses the
  // prefix to keep and must preserve committed entries. Remove the old suffix
  // from the end before writing its replacement. On successful reopen after
  // an error, the log must have an old prefix through at least the cut, or
  // the cut followed by a prefix of the replacement entries.
  [[nodiscard]] virtual std::error_code ReplaceSuffix(uint64_t keep_through, std::span<const LogEntryView> entries) = 0;

  // The caller has already published a durable snapshot through first_index - 1.
  [[nodiscard]] virtual std::error_code CompactPrefix(uint64_t first_index) = 0;
};

}  // namespace quorumkit::raft

#endif
