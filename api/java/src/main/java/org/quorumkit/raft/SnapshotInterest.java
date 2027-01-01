package org.quorumkit.raft;

import java.util.Optional;
import java.util.OptionalLong;
import org.jspecify.annotations.NullMarked;

/// Alice asks for a snapshot at 20. Another fee arrives at 21 before the save. Bob requests a copy
/// through 21. The owner can cover both requests with one save at 21.
///
/// @param place what the caller can do now
/// @param base current durable snapshot, empty before the first save
/// @param wanted greatest pending minimum across callers
/// @param pending original target to check on the same open
@NullMarked
public record SnapshotInterest(
    Place place, Optional<CommitPosition> base, OptionalLong wanted, Optional<Wait> pending) {
  /// Only COVERED establishes that the published base covers this request.
  public enum Place {
    /// Ask again after the target applies.
    BEHIND,
    /// The base covers the request or there is no applied work yet.
    COVERED,
    /// A current job can cover the request.
    JOIN,
    /// An earlier worker still owns the slot.
    DEFER,
    /// Try reserving through the greatest pending minimum.
    READY
  }

  // A simulation can keep the disk and native handle through a restart.
  // Give the new engine a fresh identity without keeping the old engine alive.
  static final class Scope {}

  /// A caller can abandon this wait without canceling a job for other callers.
  public static final class Wait {
    private final Scope scope;
    private final long index;

    Wait(Scope scope, long index) {
      this.scope = scope;
      this.index = index;
    }

    /// {@return the original inclusive minimum on this open}
    public long target() {
      return index;
    }

    long targetOn(Scope owner) {
      if (scope != owner) {
        throw new IllegalArgumentException("Snapshot wait belongs to a different open");
      }
      return index;
    }
  }
}
