package org.quorumkit.raft;

import java.util.Optional;
import java.util.OptionalLong;
import org.jspecify.annotations.NullMarked;

/// One local scheduling decision. A voter change can advance the oldest change time. A no-op
/// contributes to the entry and byte counts without starting a timer.
///
/// @param action reason for the decision
/// @param usage log sample used in the check
/// @param deadlineMillis next age check on this owner's clock, if any
@NullMarked
public record SnapshotPlan(Action action, LogUsage usage, OptionalLong deadlineMillis) {
  /// Result of a check between owner events.
  public enum Action {
    /// The last image already covers the applied index.
    UNCHANGED,
    /// The next alarm exceeds the clock range.
    CLOCK_LIMIT,
    /// No limit reached.
    WAIT,
    /// The store has no encoded byte count.
    MISSING_BYTES,
    /// A manual check requested a cut.
    MANUAL,
    /// The host reported storage pressure.
    PRESSURE,
    /// Applied work has no trustworthy age on this open.
    RECOVERED,
    /// The oldest change reached the age limit.
    AGE,
    /// The entry count reached its limit.
    ENTRIES,
    /// The byte count reached its limit.
    BYTES
  }

  /// {@return whether the owner can request a snapshot after reserving space}
  public boolean due() {
    return switch (action) {
      case MANUAL, PRESSURE, RECOVERED, AGE, ENTRIES, BYTES -> true;
      case UNCHANGED, CLOCK_LIMIT, WAIT, MISSING_BYTES -> false;
    };
  }

  /// Size of one interval of the log.
  ///
  /// @param entries number of entries including no-ops
  /// @param bytes encoded bytes where available, interpreted as an unsigned count
  public record Size(long entries, OptionalLong bytes) {}

  /// The applied index splits the log above the cut into two intervals.
  ///
  /// @param snapshot published base
  /// @param applied inclusive applied index
  /// @param tip last log entry, possibly uncommitted
  /// @param sinceSnapshot entries after the cut through the applied index
  /// @param waiting entries after the applied index through the tip
  /// @param latestChange last applied command or voter entry above the cut
  /// @param oldestMillis time of the first such change when known on this clock
  public record LogUsage(
      Optional<Diagnostics.Position> snapshot,
      long applied,
      Optional<Diagnostics.Position> tip,
      Size sinceSnapshot,
      Size waiting,
      OptionalLong latestChange,
      OptionalLong oldestMillis) {}
}
