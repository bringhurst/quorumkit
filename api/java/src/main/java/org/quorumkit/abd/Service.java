package org.quorumkit.abd;

import com.google.errorprone.annotations.Var;
import java.io.IOException;
import java.util.Optional;
import java.util.concurrent.ArrayBlockingQueue;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.CompletionException;
import java.util.concurrent.ExecutionException;
import java.util.concurrent.RejectedExecutionException;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.TimeoutException;
import org.checkerframework.checker.nullness.qual.Nullable;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.machine.Codec;
import org.quorumkit.transport.Transport;

/// What if Alice leaves while her first save is in progress? The owner marks the call admitted just
/// before entering the register. Cancellation takes the same lock. It can withdraw a queued write
/// or report an uncertain result. Only the owner can finish an admitted request.
@NullMarked
final class Service {
  private static final int MAX_PACKET = 2 * Register.MAX_VALUE + 2 * 255 + 256;
  private static final long RETRY_NANOS = TimeUnit.MILLISECONDS.toNanos(50);
  private static final Codec<byte[]> BYTES = Codec.of(byte[]::clone, byte[]::clone);

  private sealed interface Event {}

  private static final class Packet implements Event {
    final int sender;
    final byte[] bytes;

    Packet(int sender, byte[] bytes) {
      this.sender = sender;
      this.bytes = bytes.clone();
    }
  }

  private enum Stop implements Event {
    INSTANCE
  }

  private static final class Call implements Event {
    final Optional<byte[]> value;
    final long deadline;
    final CompletableFuture<Step<byte[]>> reply = new CompletableFuture<>();
    boolean admitted;

    Call(Optional<byte[]> value, long deadline) {
      this.value = value;
      this.deadline = deadline;
    }
  }

  @FunctionalInterface
  interface Open {
    Register<byte[]> open(Codec<byte[]> bytes) throws IOException;
  }

  private final Abd group;
  private final int peer;
  private final Transport transport;
  private final ArrayBlockingQueue<Event> queue = new ArrayBlockingQueue<>(128);
  private final CompletableFuture<Boolean> started = new CompletableFuture<>();
  private final CompletableFuture<Boolean> stopped = new CompletableFuture<>();
  private volatile @Nullable Thread owner;

  // Hold this object's lock only for admission, cancellation and completion. A stalled save must
  // leave the caller free to stop waiting.
  private @Nullable Call pending;
  private volatile boolean closed;

  private Service(Abd group, int peer, Transport transport) {
    this.group = group;
    this.peer = peer;
    this.transport = transport;
  }

  static Service start(Abd group, int peer, Transport transport, Open open) throws IOException {
    if (peer < 0 || peer >= group.size()) {
      throw new IllegalArgumentException("Peer outside the register group");
    }
    var service = new Service(group, peer, transport);
    Thread.ofPlatform().name("quorumkit-sign-" + peer).start(() -> service.run(open));
    try {
      service.started.join();
    } catch (CompletionException failure) {
      throw problem(failure.getCause());
    }
    return service;
  }

  private void run(Open open) {
    owner = Thread.currentThread();
    try {
      var route = transport.bind(group.group(), peer, this::receive);
      try (var register = open.open(BYTES)) {
        started.complete(true);
        pump(register);
      } finally {
        route.close();
      }
    } catch (Throwable failure) {
      if (failure instanceof InterruptedException) {
        Thread.currentThread().interrupt();
      }
      stop(failure);
      started.completeExceptionally(failure);
    } finally {
      stopped.complete(true);
    }
  }

  private synchronized boolean receive(int sender, byte[] bytes) {
    if (closed
        || sender < 0
        || sender >= group.size()
        || sender == peer
        || bytes.length > MAX_PACKET
        || queue.remainingCapacity() == 0) {
      return false;
    }
    return queue.offer(new Packet(sender, bytes));
  }

  private void pump(Register<byte[]> register) throws IOException, InterruptedException {
    @Var long nextRetry = 0;
    while (!closed) {
      // Check the timer even with a full queue of incoming requests.
      var request = register.status().pending();
      long left = nextRetry - System.nanoTime();
      @Nullable Event event;
      if (request.isEmpty()) {
        event = queue.take();
      } else {
        event = left <= 0 ? null : queue.poll(left, TimeUnit.NANOSECONDS);
      }
      if (event == Stop.INSTANCE) {
        return;
      }

      Step<byte[]> step;
      if (event == null) {
        step = register.retry();
        nextRetry = System.nanoTime() + RETRY_NANOS;
      } else if (event instanceof Packet packet) {
        step = register.receive(packet.sender, packet.bytes);
      } else {
        var call = (Call) event;
        if (!admit(call)) {
          continue;
        }
        step =
            call.value.isEmpty()
                ? register.beginRead()
                : register.beginWrite(call.value.orElseThrow());
        nextRetry = System.nanoTime() + RETRY_NANOS;
      }

      var expected = request.or(step::started);
      if (step.read().isPresent() || step.written().isPresent()) {
        var actual =
            step.read()
                .map(ReadResult::request)
                .or(() -> step.written().map(WriteReceipt::request));
        if (!expected.equals(actual)) {
          throw new IllegalStateException("Register completed a different request");
        }
        finish(step);
      }
      for (var packet : step.outgoing()) {
        transport.send(group.group(), peer, packet.to(), packet.bytes());
      }
    }
  }

  void checkWriter() {
    if (group.writer().orElse(peer) != peer) {
      throw new IllegalStateException("Only the designated writer can change the sign");
    }
  }

  Step<byte[]> call(Optional<byte[]> value, long deadline)
      throws IOException, TimeoutException, InterruptedException {
    checkBlocking();
    if (Thread.currentThread().isInterrupted()) {
      throw new InterruptedException("Interrupted before admission");
    }
    var call = new Call(value, deadline);
    enqueue(call);

    try {
      return call.reply.get(Math.max(0, deadline - System.nanoTime()), TimeUnit.NANOSECONDS);
    } catch (InterruptedException interrupted) {
      Thread.currentThread().interrupt();
      if (uncertain(call)) {
        throw new InterruptedWriteException(interrupted);
      }
      throw interrupted;
    } catch (TimeoutException timeout) {
      if (uncertain(call)) {
        throw new WriteUnknownException(timeout);
      }
      throw timeout;
    } catch (ExecutionException failure) {
      if (uncertain(call)) {
        throw new WriteUnknownException(failure.getCause() == null ? failure : failure.getCause());
      }
      if (failure.getCause() instanceof TimeoutException timeout) {
        throw timeout;
      }
      throw problem(failure.getCause());
    }
  }

  private synchronized void enqueue(Call call) throws TimeoutException {
    if (closed) {
      throw new IllegalStateException("Register client closed");
    }
    if (call.deadline - System.nanoTime() <= 0) {
      throw new TimeoutException("Register deadline passed before admission");
    }
    if (pending != null || !queue.offer(call)) {
      throw new RejectedExecutionException("Register peer busy");
    }
    pending = call;
  }

  private synchronized boolean admit(Call call) {
    if (pending != call) {
      return false;
    }
    if (call.deadline - System.nanoTime() <= 0) {
      pending = null;
      call.reply.completeExceptionally(new TimeoutException("Register deadline passed in queue"));
      return false;
    }
    call.admitted = true;
    return true;
  }

  private synchronized boolean uncertain(Call call) {
    if (!call.admitted && pending == call) {
      pending = null;
      queue.remove(call);
    }
    return call.admitted && call.value.isPresent();
  }

  private synchronized void finish(Step<byte[]> step) {
    var call = pending;
    if (call != null) {
      pending = null;
      call.reply.complete(step);
    }
  }

  private static IOException problem(@Nullable Throwable cause) {
    if (cause instanceof RuntimeException failure) {
      throw failure;
    }
    if (cause instanceof Error failure) {
      throw failure;
    }
    return cause instanceof IOException failure ? failure : new IOException(cause);
  }

  private void checkBlocking() {
    if (owner == Thread.currentThread()) {
      throw new IllegalStateException("A register peer cannot wait on its own thread");
    }
  }

  private synchronized void stop(Throwable failure) {
    closed = true;
    queue.clear();
    queue.add(Stop.INSTANCE);
    var call = pending;
    if (call != null) {
      pending = null;
      call.reply.completeExceptionally(failure);
    }
  }

  void close() {
    checkBlocking();
    stop(new IOException("Register client closed"));
    stopped.join();
  }
}
