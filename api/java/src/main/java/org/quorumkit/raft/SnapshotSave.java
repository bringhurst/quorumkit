package org.quorumkit.raft;

import java.time.Duration;
import java.util.Optional;
import org.jspecify.annotations.NullMarked;

/// Did the snapshot reach disk? Only [Result#COMPLETE] includes the finished log edit. Durations
/// measure native host work, even on a virtual clock. A skipped step takes zero time.
///
/// @param result outcome of one local save
/// @param trigger reason at admission, MANUAL for a direct save
/// @param cut inclusive position once the driver chose a cut
/// @param ownerMillis start of the owner event on this replica's millisecond clock
/// @param stateBytes application bytes offered
/// @param imageBytes encoded image before file framing, zero if encoding never finished
/// @param elapsed host time including the log edit
/// @param encode time in the native image encoder
/// @param publish time publishing the image
@NullMarked
public record SnapshotSave(
    Result result,
    SnapshotPlan.Action trigger,
    Optional<Diagnostics.Position> cut,
    long ownerMillis,
    long stateBytes,
    long imageBytes,
    Duration elapsed,
    Duration encode,
    Duration publish) {
  /// What the native writer finished.
  public enum Result {
    /// Published the image and finished the log edit.
    COMPLETE,
    /// No compatible reader was configured.
    NO_READER,
    /// The application state exceeded the limit.
    TOO_LARGE,
    /// No new cut was available.
    REFUSED,
    /// The driver could not select the cut.
    SELECTION_FAILED,
    /// Native image encoding failed.
    ENCODING_FAILED,
    /// The new name did not reach disk.
    UNCHANGED,
    /// Either image can survive. Stop and inspect the store.
    UNCERTAIN,
    /// The new image is durable. Check the log on reopen.
    PUBLISHED_INCOMPLETE
  }

  static SnapshotSave tooLarge(long now, int size) {
    return new SnapshotSave(
        Result.TOO_LARGE,
        SnapshotPlan.Action.MANUAL,
        Optional.empty(),
        now,
        size,
        0,
        Duration.ZERO,
        Duration.ZERO,
        Duration.ZERO);
  }
}
