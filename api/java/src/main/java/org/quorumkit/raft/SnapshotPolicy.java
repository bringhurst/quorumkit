package org.quorumkit.raft;

import java.time.Duration;
import java.util.Optional;
import java.util.OptionalLong;
import org.jspecify.annotations.NullMarked;

/// When should an owner freeze the next applied prefix? Omit a threshold to disable it.
///
/// @param maxLogEntries number of applied entries after the last cut
/// @param maxLogBytes encoded bytes in those entries
/// @param maxAge age of the oldest applied change in whole milliseconds
/// @param minGap minimum applied entries for an entry or byte trigger
@NullMarked
public record SnapshotPolicy(
    OptionalLong maxLogEntries, OptionalLong maxLogBytes, Optional<Duration> maxAge, long minGap) {
  /// Start with manual capture and a one-entry gap.
  public SnapshotPolicy() {
    this(OptionalLong.empty(), OptionalLong.empty(), Optional.empty(), 1);
  }

  /// Check limits before passing them to a voter.
  ///
  /// @throws IllegalArgumentException for a nonpositive or unrepresentable threshold
  public SnapshotPolicy {
    if (minGap < 1
        || minGap == Long.MAX_VALUE
        || maxLogEntries.orElse(1) < 1
        || maxLogEntries.orElse(1) == Long.MAX_VALUE
        || maxLogBytes.orElse(1) < 1) {
      throw new IllegalArgumentException(
          "Use positive snapshot limits and leave room for the next index");
    }
    maxAge.ifPresent(age -> {
      try {
        if (age.toMillis() < 1 || !Duration.ofMillis(age.toMillis()).equals(age)) {
          throw new IllegalArgumentException("Use a positive age in whole milliseconds");
        }
      } catch (ArithmeticException overflow) {
        throw new IllegalArgumentException("Snapshot age does not fit in milliseconds", overflow);
      }
    });
  }

  /// Which event prompted the check?
  public enum Check {
    /// Apply the configured limits.
    ROUTINE,
    /// The owner requested a snapshot.
    MANUAL,
    /// Storage pressure can bypass the gap.
    PRESSURE
  }
}
