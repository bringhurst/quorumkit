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
@NullMarked
public final class Watch<T> implements AutoCloseable {
  /// A snapshot of the node and its immediate children at one tree revision.
  public record Observation<T>(
      long revision, Optional<Versioned<T>> current, List<String> children) {
    public Observation(long revision, Optional<Versioned<T>> current, List<String> children) {
      this.revision = revision;
      this.current = current;
      this.children = List.copyOf(children);
    }

    /// The absolute paths of the node's children at this revision.
    public List<String> childPaths() {
      return children;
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

  @Override
  @SuppressWarnings("Interruption") // A reader registers for cancellation only inside next().
  public synchronized void close() {
    closed = true;
    if (reader != null) {
      reader.interrupt();
    }
  }
}
