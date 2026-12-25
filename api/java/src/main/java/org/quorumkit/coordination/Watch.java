package org.quorumkit.coordination;

import com.google.errorprone.annotations.Var;
import java.time.Duration;
import java.util.List;
import java.util.Optional;
import org.checkerframework.checker.nullness.qual.Nullable;
import org.jspecify.annotations.NullMarked;

/// Observe a node and its children together. The first call returns current state. Each later call
/// waits for a newer tree revision. Slow readers can skip intermediate values and unrelated writes
/// can wake the watch. Check the current state on every wake.
///
/// @param <T> type of the value being watched
@NullMarked
public final class Watch<T> implements AutoCloseable {
  /// A snapshot of the node and its immediate children at one tree revision.
  ///
  /// @param <T> type of the observed value
  /// @param revision position of this observation in the whole tree
  /// @param current value and version, empty if the path is missing
  /// @param childPaths absolute paths of the node's immediate children in lexical order
  public record Observation<T>(
      long revision, Optional<Versioned<T>> current, List<String> childPaths) {
    /// Capture a read and take a copy of its child paths.
    ///
    /// @param revision tree revision of the read
    /// @param current value and version, empty if the path is missing
    /// @param childPaths children seen by the same read
    public Observation(long revision, Optional<Versioned<T>> current, List<String> childPaths) {
      this.revision = revision;
      this.current = current;
      this.childPaths = List.copyOf(childPaths);
    }
  }

  private final Node<T> node;
  private long revision = -1;
  private boolean closed;
  private @Nullable Thread reader;

  Watch(Node<T> node) {
    this.node = node;
  }

  /// A watch has one reader. Closing it interrupts a blocked read.
  ///
  /// @param timeout total time for the wait and the quorum reads
  /// @return the first observation or one at a newer tree revision
  /// @throws IllegalStateException if the watch is closed or already has a reader
  /// @throws org.quorumkit.raft.RequestTimeoutException if the deadline passes before an
  ///   observation is ready
  /// @throws InterruptedException if the calling thread is interrupted, including by [#close()]
  public Observation<T> next(Duration timeout) throws InterruptedException {
    synchronized (this) {
      if (closed || reader != null) {
        throw new IllegalStateException("Watch closed or busy");
      }
      reader = Thread.currentThread();
    }

    try {
      var deadline = node.session.deadline(timeout);
      @Var Observation<T> update;
      do {
        update = node.observe(revision, deadline.remaining());
      } while (revision == update.revision());

      revision = update.revision();
      return update;
    } finally {
      synchronized (this) {
        reader = null;
      }
    }
  }

  /// Stop this watch and interrupt its reader, leaving the session open.
  @Override
  @SuppressWarnings("Interruption") // A reader registers for cancellation only inside next().
  public synchronized void close() {
    closed = true;
    if (reader != null) {
      reader.interrupt();
    }
  }
}
