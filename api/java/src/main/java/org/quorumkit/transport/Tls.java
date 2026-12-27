package org.quorumkit.transport;

import static java.nio.charset.StandardCharsets.UTF_8;

import java.nio.file.Path;
import java.time.Duration;
import java.util.Objects;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.CompletionStage;
import org.checkerframework.checker.nullness.qual.Nullable;
import org.jspecify.annotations.NullMarked;

/// Who answered this call? Each route pins the peer's certificate. The SDK checks both identities,
/// the group and the call number on the TLS connection. Give each local endpoint its own directory
/// with `peers`, `identity.key` and the enrolled certificates. Build with `-Ptransport=true`.
///
/// ```
/// var link = new Tls(keys, Duration.ofSeconds(1));
/// try (var route = link.bind("orders", "a", this::receive)) {
///   byte[] receipt = link.send("orders", "a", "b", order).toCompletableFuture().get();
/// }
/// ```
///
/// A timeout, lost reply or cancellation can leave the remote result unknown. The protocol decides
/// whether to try again. Close the registration to stop delivery, release the listener and fail
/// outstanding calls. Bind again to read a new roster.
@NullMarked
public final class Tls {
  private final String directory;
  private final int timeout;
  private volatile @Nullable TlsLoop route;

  /// Configure one endpoint. [#bind] opens the listener.
  ///
  /// @param directory private TLS directory, separate from the peer's store
  /// @param timeout time per exchange, in whole milliseconds from 1 to 60000
  /// @throws IllegalArgumentException for an invalid path or timeout
  public Tls(Path directory, Duration timeout) {
    this.directory = directory.toAbsolutePath().toString();
    if (directory.toString().isEmpty()
        || this.directory.indexOf('\0') >= 0
        || !UTF_8.newEncoder().canEncode(this.directory)) {
      throw new IllegalArgumentException("Invalid TLS directory");
    }

    if (timeout.compareTo(Duration.ofMillis(1)) < 0
        || timeout.compareTo(Duration.ofMinutes(1)) > 0
        || timeout.toNanos() % 1_000_000 != 0) {
      throw new IllegalArgumentException("Allow 1 to 60000 whole milliseconds per exchange");
    }
    this.timeout = Math.toIntExact(timeout.toMillis());
  }

  /// Open one route. Group and peer names take 1 to 256 UTF-8 bytes.
  ///
  /// @param group shared group name
  /// @param local name enrolled for this key
  /// @param receiver handler for requests from other enrolled peers
  /// @return the registration that owns the listener
  /// @throws IllegalArgumentException for an invalid name
  /// @throws IllegalStateException if already bound or the listener cannot open
  public synchronized Transport.Registration bind(String group, String local, Receiver receiver) {
    if (route != null) {
      throw new IllegalStateException("TLS endpoint already bound");
    }
    if (!valid(group) || !valid(local)) {
      throw new IllegalArgumentException("Invalid TLS group or peer name");
    }

    var loop = new TlsLoop(group, local, timeout, Objects.requireNonNull(receiver));

    // A receiver can send another request as soon as the owner starts listening.
    route = loop;
    try {
      loop.start(directory);
      return () -> unbind(loop);
    } catch (RuntimeException | Error failure) {
      route = null;
      throw failure;
    }
  }

  private void unbind(TlsLoop loop) {
    loop.close();
    synchronized (this) {
      if (route == loop) {
        route = null;
      }
    }
  }

  /// Queue a copy of one request. The stage completes with an owned reply. Use
  /// `toCompletableFuture().cancel(false)` to stop waiting. A busy route fails the call with
  /// [java.util.concurrent.RejectedExecutionException]. The call can also fail with
  /// [java.util.concurrent.TimeoutException], [javax.net.ssl.SSLHandshakeException] or
  /// [java.io.IOException].
  ///
  /// @param group bound group
  /// @param local bound peer
  /// @param peer enrolled destination
  /// @param request up to 68 MiB
  /// @return a future for this call, completed exceptionally on refusal or delivery failure
  public CompletionStage<byte[]> send(String group, String local, String peer, byte[] request) {
    var loop = route;
    if (loop == null) {
      return CompletableFuture.failedFuture(new IllegalStateException("TLS endpoint closed"));
    }
    if (!loop.group.equals(group)
        || !loop.local.equals(local)
        || !valid(peer)
        || local.equals(peer)
        || request.length > NativeTls.MAX_PACKET) {
      return CompletableFuture.failedFuture(
          new IllegalArgumentException("Invalid TLS route or request"));
    }

    return loop.send(peer, request);
  }

  private static boolean valid(String value) {
    return !value.isEmpty()
        && value.length() <= 256
        && value.indexOf('\0') < 0
        && UTF_8.newEncoder().canEncode(value)
        && value.getBytes(UTF_8).length <= 256;
  }

  /// Handle one call on the listener thread. Return promptly. Complete the stage when the reply can
  /// leave. Finish each stage even after a timeout to free its place in the queue. Close the
  /// registration from outside the handler.
  @FunctionalInterface
  public interface Receiver {
    /// Deliver a complete request after authentication.
    ///
    /// @param sender peer named by the certificate
    /// @param request owned request bytes
    /// @return a stage with the reply, completed exceptionally to drop the call
    CompletionStage<byte[]> receive(String sender, byte[] request);
  }
}
