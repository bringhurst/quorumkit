package org.quorumkit.raft;

import com.google.errorprone.annotations.InlineMe;
import java.time.Duration;
import java.util.Objects;
import org.jspecify.annotations.NullMarked;

/// Reads and writes run on the local leader. A replica checks the current term for each call. A
/// leadership handle uses the term in which it was acquired. Neither path retries a write.
///
/// One timeout covers the whole call. Interruption stops the wait. A command already sent to the
/// driver may still commit. See [OutcomeUnknownException] before writing a retry loop.
@NullMarked
public abstract sealed class Operations<S, C, R> permits Replica, Leadership {
  final Engine<S, C, R> engine;

  Operations(Engine<S, C, R> engine) {
    this.engine = engine;
  }

  abstract long expectedTerm();

  /// Wait for the command to commit and apply locally. Return its own result.
  public final R submit(C command) throws InterruptedException {
    return submit(command, engine.config.timeout);
  }

  /// Use this timeout for the entire write, including local application.
  public final R submit(C command, Duration timeout) throws InterruptedException {
    return submitWithPosition(command, timeout).result();
  }

  /// Keep the position when a follower will serve the next read.
  public final Applied<R> submitWithPosition(C command) throws InterruptedException {
    return submitWithPosition(command, engine.config.timeout);
  }

  /// Return the result and its committed position under one deadline.
  public final Applied<R> submitWithPosition(C command, Duration timeout)
      throws InterruptedException {
    return engine.submit(expectedTerm(), Objects.requireNonNull(command), timeout);
  }

  /// Establish a fresh quorum and capture a linearizable view. Use the returned immutable state for
  /// every field of one observation.
  public final S readWithQuorum() throws InterruptedException {
    return readWithQuorum(engine.config.timeout);
  }

  /// Confirm leadership with a quorum and wait for local application within the timeout.
  public final S readWithQuorum(Duration timeout) throws InterruptedException {
    return engine.read(expectedTerm(), timeout);
  }

  /// @deprecated Use [#readWithQuorum()].
  @InlineMe(replacement = "this.readWithQuorum()")
  @Deprecated
  public final S read() throws InterruptedException {
    return readWithQuorum();
  }

  /// @deprecated Use [#readWithQuorum(Duration)].
  @InlineMe(replacement = "this.readWithQuorum(timeout)")
  @Deprecated
  public final S read(Duration timeout) throws InterruptedException {
    return readWithQuorum(timeout);
  }
}
