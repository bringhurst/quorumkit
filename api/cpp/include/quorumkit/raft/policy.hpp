// Which changes can the next local snapshot cover?
#pragma once

#include <cstdint>
#include <optional>

#include "quorumkit/raft/types.hpp"

namespace quorumkit::raft {

// One owner's visible log at three inclusive positions. A snapshot can
// cover the applied part after the host finishes all application work.
// The remaining entries still need the log. Byte counts exclude the
// snapshot itself, file metadata and any hidden prefix in a live segment.
struct LogUsage {
  struct Size {
    uint64_t entries = 0;
    std::optional<uint64_t> bytes;  // Absent if the store has no encoded size.
  };

  struct Changes {
    uint64_t latest_index;  // Last applied command or voter entry above the cut.
    // First such application on the owner clock. A recovered prefix can
    // have an unknown age. Never use a timestamp from another open.
    std::optional<TimeMs> oldest_ms;
  };

  LogPosition snapshot{};
  uint64_t applied = 0;
  LogPosition tip{};
  Size since_snapshot;               // (snapshot.index, applied]
  Size waiting;                      // (applied, tip.index]
  std::optional<Changes> changes{};  // Empty for a quiet prefix of no-ops.
};

// Apply a rate to one writer pool or one voter's outgoing snapshots.
// The two budgets refill independently.
struct SnapshotRate {
  uint64_t bytes_per_second;
  uint64_t burst_bytes;
};

// A missing threshold disables that trigger. Enabled limits and the
// minimum entry gap must be positive. Manual capture is the default.
struct SnapshotPolicy {
  std::optional<uint64_t> max_log_entries{};
  std::optional<uint64_t> max_log_bytes{};
  std::optional<TimeMs> max_age_ms{};
  uint64_t min_gap = 1;
};

enum class SnapshotCheck : uint8_t { kRoutine, kManual, kPressure };

struct SnapshotPlan {
  enum class Action : uint8_t {
    kUnchanged = 1,
    kClockLimit,
    kWait,
    kMissingBytes,
    kManual,
    kPressure,
    kRecovered,
    kAge,
    kEntries,
    kBytes,
  };

  LogUsage usage;
  Action action = Action::kUnchanged;
  std::optional<TimeMs> deadline_ms;  // Next age check, even if bytes are missing.

  [[nodiscard]] bool Due() const {
    return action == Action::kManual || action == Action::kPressure || action == Action::kRecovered ||
           action == Action::kAge || action == Action::kEntries || action == Action::kBytes;
  }
};

}  // namespace quorumkit::raft
