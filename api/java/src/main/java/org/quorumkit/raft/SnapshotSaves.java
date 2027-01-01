package org.quorumkit.raft;

import java.util.ArrayList;
import java.util.List;
import java.util.Optional;
import java.util.concurrent.atomic.AtomicReference;
import org.jspecify.annotations.NullMarked;

/// Completed snapshot saves since the previous drain on this open.
///
/// @param records first 16 attempts in completion order
/// @param dropped later attempts missed by the batch, up to [Long#MAX_VALUE]
@NullMarked
public record SnapshotSaves(List<SnapshotSave> records, long dropped) {
  /// Copy the list before handing the batch to another thread.
  public SnapshotSaves(List<SnapshotSave> records, long dropped) {
    this.records = List.copyOf(records);
    this.dropped = dropped;
  }

  private static final SnapshotSaves EMPTY = new SnapshotSaves(List.of(), 0);

  private SnapshotSaves append(SnapshotSave save) {
    if (records.size() == 16) {
      return new SnapshotSaves(records, dropped == Long.MAX_VALUE ? dropped : dropped + 1);
    }

    var next = new ArrayList<>(records);
    next.add(save);
    return new SnapshotSaves(next, dropped);
  }

  // Only the voter adds a record. Any thread can take the batch.
  static final class Log {
    private final AtomicReference<SnapshotSaves> pending = new AtomicReference<>(EMPTY);
    private volatile Optional<SnapshotSave> latest = Optional.empty();

    void add(SnapshotSave save) {
      latest = Optional.of(save);
      var before = pending.get();
      if (!pending.compareAndSet(before, before.append(save))) {
        // A reader took the old batch. Every other reader can only put EMPTY
        // here, so the voter can publish the first new record without retrying.
        pending.set(EMPTY.append(save));
      }
    }

    Optional<SnapshotSave> latest() {
      return latest;
    }

    SnapshotSaves take() {
      return pending.getAndSet(EMPTY);
    }
  }
}
