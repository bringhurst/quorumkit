package org.quorumkit.paxos;

import java.io.IOException;
import java.time.Duration;
import java.util.Optional;
import java.util.concurrent.TimeoutException;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.machine.Codec;

/// When can Alice take her receipt home? Bob can still win the slot she was given. Wait until the
/// local peer applies Alice's command there. Include her identity and request number so another
/// desk can recognize a retry. See [PaxosGroup#createClient].
///
/// Each peer serves one local call at a time. A second caller gets a
/// [java.util.concurrent.RejectedExecutionException]. Use one proposer at a time for progress.
/// Calling another peer can start a competing ballot. The codec must support concurrent use by the
/// caller encoding commands and the peer applying them. A caller can use a virtual thread.
///
/// @param <S> immutable state
/// @param <C> command type
/// @param <R> result of applying a command
@NullMarked
public final class Client<S, C, R> implements AutoCloseable {
  private static final Duration DEFAULT_TIMEOUT = Duration.ofSeconds(5);

  private final Service<S, R> service;
  private final Codec<C> commands;

  Client(Service<S, R> service, Codec<C> commands) {
    this.service = service;
    this.commands = commands;
  }

  /// {@return the fixed group this client serves}
  public PaxosGroup group() {
    return service.group();
  }

  /// {@return local queue sizes, refusals and time to resume draining after congestion}
  public InboxStatus inbox() {
    return service.inbox();
  }

  /// Submit one command with a five-second timeout.
  ///
  /// @param command value to replicate
  /// @return the applied result
  /// @throws IOException on failure, including [OutcomeUnknownException] after admission
  /// @throws TimeoutException if time ran out before admission
  /// @throws InterruptedException on interruption, including [InterruptedOrderException] after
  ///   admission
  public R submit(C command) throws IOException, TimeoutException, InterruptedException {
    return submit(command, DEFAULT_TIMEOUT);
  }

  /// Prepare a ballot if needed and submit the command once. A timeout or interruption before
  /// admission withdraws the request. After admission a command can take effect even if its reply
  /// never arrives. Retry with the same request number and bytes on a machine that remembers prior
  /// receipts.
  ///
  /// @param command value to replicate
  /// @param timeout time available for encoding, preparation and replication
  /// @return the applied result
  /// @throws LimitException if the peer has run out of ballots or slots
  /// @throws IOException on failure, including [OutcomeUnknownException] after admission
  /// @throws TimeoutException if time ran out before admission
  /// @throws InterruptedException on interruption, including [InterruptedOrderException] after
  ///   admission
  public R submit(C command, Duration timeout)
      throws IOException, TimeoutException, InterruptedException {
    long deadline = deadline(timeout);
    var bytes = commands.encode(command);
    if (bytes.length > Paxos.MAX_COMMAND_BYTES) {
      throw new IllegalArgumentException("Paxos command exceeds 1024 bytes");
    }

    // A codec may reuse its buffer as soon as the caller stops waiting.
    return service.call(Optional.of(bytes.clone()), deadline).result().orElseThrow();
  }

  /// {@return a fresh state, allowing five seconds for the read}
  ///
  /// @throws IOException if the peer fails or loses its ballot
  /// @throws TimeoutException if time ran out
  /// @throws InterruptedException on interruption
  public S readWithQuorum() throws IOException, TimeoutException, InterruptedException {
    return readWithQuorum(DEFAULT_TIMEOUT);
  }

  /// Choose a fresh marker and apply every entry through it. Each attempt costs one log slot once
  /// the leader admits it. A timeout can leave the marker in the log.
  ///
  /// @param timeout time available for preparation and the read
  /// @return the state through the marker, possibly including later commands
  /// @throws LimitException if the peer has run out of ballots or slots
  /// @throws IOException if the peer fails or loses its ballot
  /// @throws TimeoutException if time ran out
  /// @throws InterruptedException on interruption
  public S readWithQuorum(Duration timeout)
      throws IOException, TimeoutException, InterruptedException {
    return service.call(Optional.empty(), deadline(timeout)).state();
  }

  private static long deadline(Duration timeout) throws TimeoutException {
    if (!timeout.isPositive()) {
      throw new TimeoutException("No time left to start a Paxos call");
    }
    return System.nanoTime() + timeout.toNanos();
  }

  /// Stop the local peer and release its route. Wake the caller and wait for any active disk call.
  /// The host keeps the store and transport. An admitted command can still take effect.
  @Override
  public void close() {
    service.close();
  }
}
