package org.quorumkit.raft;

import java.time.Duration;
import java.util.Objects;
import org.jspecify.annotations.NullMarked;

/// Reads and writes run on the local leader. A replica checks the current term for each call. A
/// leadership handle stays in the term that issued it. Each call makes one attempt.
///
/// Suppose Ada pays for an order and the leader crashes before she gets a reply. Is it safe to
/// submit again? A [RejectedException] means the write never entered the log. After an
/// [OutcomeUnknownException], the original write could still commit. Give each order a unique
/// number and have the state machine return the saved receipt if it sees that number again.
///
/// One deadline covers the whole call. Overloads without a timeout use [Raft#requestTimeout]. Give
/// a timed call at least one millisecond. Interruption stops the wait and leaves the interrupt flag
/// set. An [InterruptedWriteException] means the peer admitted the command and it can still commit.
/// A plain [InterruptedException] withdraws the request before admission.
///
/// @param <S> state visible to readers
/// @param <C> command written to the log
/// @param <R> result of applying one command
@NullMarked
public abstract sealed class Operations<S, C, R> permits Replica, Leadership {
  final Engine<S, C, R> engine;

  Operations(Engine<S, C, R> engine) {
    this.engine = engine;
  }

  abstract long expectedTerm();

  /// {@return the group name to check before routing an order or retry to this log}
  public final String group() {
    return engine.config.group;
  }

  /// Wait for the command to commit and apply locally.
  ///
  /// @param command operation to append to this group's log
  /// @return the result of applying this command at its committed index
  /// @throws RejectedException if the peer refuses to append the command
  /// @throws RequestTimeoutException if the deadline expires before the driver takes the write
  /// @throws OutcomeUnknownException if the write may have committed without a reply
  /// @throws InterruptedException on interruption, including [InterruptedWriteException] after
  ///   admission
  public final R submit(C command) throws InterruptedException {
    return submit(command, engine.config.timeout);
  }

  /// Submit one command with a deadline for this call.
  ///
  /// @param command operation to append to this group's log
  /// @param timeout total time for queueing, commit and application
  /// @return the result of applying this command at its committed index
  /// @throws RejectedException if the peer refuses to append the command
  /// @throws RequestTimeoutException if the deadline expires before the driver takes the write
  /// @throws OutcomeUnknownException if the write may have committed without a reply
  /// @throws InterruptedException on interruption, including [InterruptedWriteException] after
  ///   admission
  public final R submit(C command, Duration timeout) throws InterruptedException {
    return submitWithPosition(command, timeout).result();
  }

  /// Submit one command and keep the position for a later read on a follower.
  ///
  /// @param command operation to append to this group's log
  /// @return the command result and a receipt for [Replica#readAtLeast]
  /// @throws RejectedException if the peer refuses to append the command
  /// @throws RequestTimeoutException if the deadline expires before the driver takes the write
  /// @throws OutcomeUnknownException if the write may have committed without a reply
  /// @throws InterruptedException on interruption, including [InterruptedWriteException] after
  ///   admission
  public final Applied<R> submitWithPosition(C command) throws InterruptedException {
    return submitWithPosition(command, engine.config.timeout);
  }

  /// Wait for the command's result and log position under one deadline.
  ///
  /// @param command operation to append to this group's log
  /// @param timeout total time for queueing, commit and application
  /// @return the command result and a receipt for [Replica#readAtLeast]
  /// @throws RejectedException if the peer refuses to append the command
  /// @throws RequestTimeoutException if the deadline expires before the driver takes the write
  /// @throws OutcomeUnknownException if the write may have committed without a reply
  /// @throws InterruptedException on interruption, including [InterruptedWriteException] after
  ///   admission
  public final Applied<R> submitWithPosition(C command, Duration timeout)
      throws InterruptedException {
    return engine.submit(expectedTerm(), Objects.requireNonNull(command), timeout);
  }

  /// Establish a fresh quorum and capture a linearizable view. Use the returned immutable state for
  /// every field of one observation.
  ///
  /// @return immutable state through the confirmed read index or a later index
  /// @throws RejectedException if the replica cannot confirm leadership in this term
  /// @throws RequestTimeoutException if the deadline passes before the state is ready
  /// @throws InterruptedException if interrupted while waiting for a fresh view
  public final S readWithQuorum() throws InterruptedException {
    return readWithQuorum(engine.config.timeout);
  }

  /// Confirm leadership with a quorum and wait for local application within the timeout.
  ///
  /// @param timeout total time for the quorum check and local application
  /// @return immutable state through the confirmed read index or a later index
  /// @throws RejectedException if the replica cannot confirm leadership in this term
  /// @throws RequestTimeoutException if the deadline passes before the state is ready
  /// @throws InterruptedException if interrupted while waiting for a fresh view
  public final S readWithQuorum(Duration timeout) throws InterruptedException {
    return engine.read(expectedTerm(), timeout);
  }
}
