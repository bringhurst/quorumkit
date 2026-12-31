package org.quorumkit.sharding;

import com.google.errorprone.annotations.MustBeClosed;
import java.lang.foreign.MemorySegment;
import java.util.List;
import java.util.Optional;
import org.jspecify.annotations.NullMarked;

/// Look up an owner in an immutable partition map. Readers can share the index across threads.
/// Close it after use. Each result stays valid after close.
@NullMarked
public final class Ring implements AutoCloseable {
  private final MemorySegment handle;
  private final Object lock = new Object();
  private boolean closed;

  private Ring(MemorySegment handle) {
    this.handle = handle;
  }

  private Ring(List<Row> rows, boolean complete) {
    handle = NativeRing.create(List.copyOf(rows), complete);
  }

  /// Build a complete partition map.
  ///
  /// @param rows assignments in any order
  /// @return a copy that covers every key exactly once
  /// @throws IllegalArgumentException if the rows overlap or leave a gap
  @MustBeClosed
  public static Ring complete(List<Row> rows) {
    return new Ring(rows, /* complete= */ true);
  }

  /// Index just the assignments a caller has seen.
  ///
  /// @param rows known assignments in any order, possibly empty
  /// @return a copy that allows gaps between rows
  /// @throws IllegalArgumentException if the rows overlap
  @MustBeClosed
  public static Ring cache(List<Row> rows) {
    return new Ring(rows, /* complete= */ false);
  }

  // Hold the lock through the copy. Closing the index frees every borrowed row.
  private MemorySegment open() {
    if (closed) {
      throw new IllegalStateException("Ring is closed");
    }

    return handle;
  }

  /// Copy this index with one new assignment. The host commits the map and fences the old writer
  /// before the new owner starts serving requests.
  ///
  /// @param expected assignment to replace, including both endpoints
  /// @param group new owner
  /// @param generation later assignment epoch for the same range
  /// @return a new index with its own lifetime
  /// @throws IllegalArgumentException if the row has changed or the epoch fails to advance
  /// @throws IllegalStateException after close
  @MustBeClosed
  public Ring reassign(Row expected, long group, long generation) {
    synchronized (lock) {
      return new Ring(NativeRing.reassign(open(), expected, group, generation));
    }
  }

  /// Replace one assignment with two equal halves. Commit the map and fence the old writer before
  /// activating either child.
  ///
  /// @param expected assignment to replace
  /// @param left first clockwise half with a later assignment epoch
  /// @param right second half with a later assignment epoch
  /// @return a new index with its own lifetime
  /// @throws IllegalArgumentException for a stale assignment, stale epoch or invalid halves
  /// @throws IllegalStateException after close
  @MustBeClosed
  public Ring split(Row expected, Row left, Row right) {
    synchronized (lock) {
      return new Ring(NativeRing.splitRow(open(), expected, left, right));
    }
  }

  /// Replace two equal halves with one row. Commit the map and fence both writers before activating
  /// the parent.
  ///
  /// @param left expected first clockwise half
  /// @param right expected second half
  /// @param parent new assignment with an epoch later than both children
  /// @return a new index with its own lifetime
  /// @throws IllegalArgumentException for a stale assignment, stale epoch or invalid halves
  /// @throws IllegalStateException after close
  @MustBeClosed
  public Ring merge(Row left, Row right, Row parent) {
    synchronized (lock) {
      return new Ring(NativeRing.mergeRows(open(), left, right, parent));
    }
  }

  /// Find the group that owns one key.
  ///
  /// @param key unsigned key to look up
  /// @return the assignment, or empty for a gap in a cache
  /// @throws IllegalStateException after close
  public Optional<Row> lookup(long key) {
    synchronized (lock) {
      return NativeRing.lookup(open(), key);
    }
  }

  /// Find all assignments that cover any part of the query.
  ///
  /// @param query range of keys to look up
  /// @return each matching row once in ascending order of unsigned exclusive end
  /// @throws IllegalStateException after close
  public List<Row> overlaps(Range query) {
    synchronized (lock) {
      return NativeRing.query(open(), query);
    }
  }

  /// Free the index. Repeated calls have no effect.
  @Override
  public void close() {
    synchronized (lock) {
      if (!closed) {
        closed = true;
        NativeRing.destroy(handle);
      }
    }
  }
}
