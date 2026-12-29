package org.quorumkit.abd;

import java.io.IOException;
import java.time.Duration;
import java.util.Optional;
import java.util.concurrent.TimeoutException;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.machine.Codec;

/// Can Bob ask for the name without running the network? Open a client at his door. Its platform
/// thread keeps serving neighbors while Bob waits. A caller can use a virtual thread. The codec
/// runs on the caller's thread and must be safe to share across callers.
///
/// One call can be in progress at each peer. A second caller gets a
/// [java.util.concurrent.RejectedExecutionException]. A timeout before admission leaves the sign
/// alone. A lost receipt raises [WriteUnknownException]. The peer keeps trying the same request
/// until it finishes or closes. Opening the peer again discards the pending call.
///
/// @param <T> type of the name on the sign
@NullMarked
public final class Client<T> implements AutoCloseable {
  private static final Duration DEFAULT_TIMEOUT = Duration.ofSeconds(5);

  private final Service service;
  private final Codec<T> codec;

  Client(Service service, Codec<T> codec) {
    this.service = service;
    this.codec = codec;
  }

  /// {@return a fresh name, allowing five seconds for both trips}
  ///
  /// @throws IOException if the peer fails
  /// @throws TimeoutException if the caller runs out of time
  /// @throws InterruptedException if interrupted while waiting
  public T read() throws IOException, TimeoutException, InterruptedException {
    return read(DEFAULT_TIMEOUT);
  }

  /// Read the sign through a quorum.
  ///
  /// @param timeout time available for the call
  /// @return the name after write-back
  /// @throws IOException if the peer fails
  /// @throws TimeoutException if the caller runs out of time
  /// @throws InterruptedException if interrupted while waiting
  public T read(Duration timeout) throws IOException, TimeoutException, InterruptedException {
    return readWithTag(timeout).value();
  }

  /// {@return a fresh name and its version, allowing five seconds for both trips}
  ///
  /// @throws IOException if the peer fails
  /// @throws TimeoutException if the caller runs out of time
  /// @throws InterruptedException if interrupted while waiting
  public ReadResult<T> readWithTag() throws IOException, TimeoutException, InterruptedException {
    return readWithTag(DEFAULT_TIMEOUT);
  }

  /// Read the sign and the version the reader copied to a majority.
  ///
  /// @param timeout time available for the call
  /// @return the name, version and request number
  /// @throws IOException if the peer fails
  /// @throws TimeoutException if the caller runs out of time
  /// @throws InterruptedException if interrupted while waiting
  public ReadResult<T> readWithTag(Duration timeout)
      throws IOException, TimeoutException, InterruptedException {
    long deadline = deadline(timeout);
    var reply = service.call(Optional.empty(), deadline).read().orElseThrow();
    return new ReadResult<>(reply.request(), reply.tag(), codec.decode(reply.value()));
  }

  /// Write a name with a five-second timeout.
  ///
  /// @param value name to store
  /// @return receipt from a majority
  /// @throws IOException on failure, including [WriteUnknownException] after admission
  /// @throws TimeoutException if time ran out before admission
  /// @throws InterruptedException on interruption, including [InterruptedWriteException] after
  ///   admission
  public WriteReceipt write(T value) throws IOException, TimeoutException, InterruptedException {
    return write(value, DEFAULT_TIMEOUT);
  }

  /// Write an unconditional replacement. A concurrent writer can replace the name before the
  /// receipt gets back. A read followed by a write leaves time for another writer between calls.
  ///
  /// @param value name to store
  /// @param timeout time available for the call, including encoding and queueing
  /// @return the completed request and its tag
  /// @throws IOException on failure, including [WriteUnknownException] after admission
  /// @throws TimeoutException if time ran out before admission
  /// @throws InterruptedException on interruption, including [InterruptedWriteException] after
  ///   admission
  public WriteReceipt write(T value, Duration timeout)
      throws IOException, TimeoutException, InterruptedException {
    long deadline = deadline(timeout);
    service.checkWriter();
    var bytes = codec.encode(value);
    if (bytes.length > Register.MAX_VALUE) {
      throw new IllegalArgumentException("Register values can occupy at most 65536 bytes");
    }
    return service.call(Optional.of(bytes.clone()), deadline).written().orElseThrow();
  }

  private static long deadline(Duration timeout) throws TimeoutException {
    if (!timeout.isPositive()) {
      throw new TimeoutException("No time left to start a register call");
    }
    return System.nanoTime() + timeout.toNanos();
  }

  /// Stop the peer and release its route. Leave the store and the transport with their owner. A
  /// pending write may still take effect. Wait for any active disk call to return.
  @Override
  public void close() {
    service.close();
  }
}
