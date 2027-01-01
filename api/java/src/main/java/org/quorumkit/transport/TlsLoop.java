package org.quorumkit.transport;

import java.io.IOException;
import java.util.ArrayDeque;
import java.util.HashSet;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Set;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.CompletionException;
import java.util.concurrent.CompletionStage;
import java.util.concurrent.RejectedExecutionException;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.TimeoutException;
import java.util.function.Consumer;
import javax.net.ssl.SSLHandshakeException;
import org.checkerframework.checker.nullness.qual.Nullable;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.transport.NativeTls.Event;
import org.quorumkit.transport.NativeTls.Kind;

/// What if B replies as A closes its listener? Only the owner touches the streams and the call
/// numbers. Other threads queue a turn and wake that owner under the same lock used to detach it.
/// Each bind gets a fresh loop. A late answer can only reach its original loop.
@NullMarked
final class TlsLoop {
  private static final int LIMIT = 1024;
  private static final int BYTES = 128 * 1024 * 1024;

  private static final class Call {
    final String peer;
    final long deadline;
    final CompletableFuture<byte[]> result = new CompletableFuture<>();
    long number;
    boolean expiring;

    Call(String peer, long deadline) {
      this.peer = peer;
      this.deadline = deadline;
    }
  }

  final String group;
  final String local;
  private final int timeout;
  private final Tls.Receiver receiver;
  private final CompletableFuture<Boolean> started = new CompletableFuture<>();
  private final CompletableFuture<Boolean> stopped = new CompletableFuture<>();
  private volatile @Nullable Thread owner;

  // The owner sends in admission order. Every call gets the same time allowance.
  private final LinkedHashMap<Long, Call> pending = new LinkedHashMap<>();

  private final ArrayDeque<Consumer<NativeTls>> queue = new ArrayDeque<>();
  private final Set<Call> calls = new HashSet<>();
  private @Nullable NativeTls listener;
  private int queuedBytes;
  private int deliveries;
  private int deliveredBytes;
  private int completions;
  private int completingBytes;

  TlsLoop(String group, String local, int timeout, Tls.Receiver receiver) {
    this.group = group;
    this.local = local;
    this.timeout = timeout;
    this.receiver = receiver;
  }

  void start(String directory) {
    Thread.ofPlatform().name("quorumkit-tls-" + local).start(() -> run(directory));
    try {
      started.join();
    } catch (CompletionException failure) {
      if (failure.getCause() instanceof IllegalStateException problem) {
        throw problem;
      }
      throw new IllegalStateException("Build the SDK with -Ptransport=true", failure.getCause());
    }
  }

  private void run(String directory) {
    owner = Thread.currentThread();
    try (var tls = new NativeTls(group, local, directory, timeout)) {
      synchronized (this) {
        listener = tls;
      }
      started.complete(true);

      try {
        pump(tls);
      } finally {
        // No wake may race the native close.
        synchronized (this) {
          listener = null;
        }
      }
    } catch (Throwable failure) {
      started.completeExceptionally(failure);
      stop(failure);
      return;
    }
    stop(new IllegalStateException("TLS endpoint closed"));
  }

  void close() {
    if (Thread.currentThread() == owner) {
      throw new IllegalStateException("Close the TLS route outside the receiver");
    }

    synchronized (this) {
      if (listener != null) {
        listener.wake();
        listener = null;
      }
    }

    stopped.join();
  }

  synchronized CompletableFuture<byte[]> send(String peer, byte[] request) {
    var endpoint = listener;
    if (endpoint == null) {
      return CompletableFuture.failedFuture(new IllegalStateException("TLS endpoint closed"));
    }
    if (calls.size() + completions >= LIMIT || request.length > BYTES - queuedBytes) {
      return CompletableFuture.failedFuture(new RejectedExecutionException("TLS queue full"));
    }

    var call = new Call(peer, System.nanoTime() + TimeUnit.MILLISECONDS.toNanos(timeout));
    var copy = request.clone();

    queuedBytes += copy.length;
    calls.add(call);
    queue.add(tls -> dispatch(tls, call, copy));
    endpoint.wake();

    CompletionStage<byte[]> result = call.result;
    result.whenComplete((bytes, failure) -> {
      if (call.result.isCancelled()) {
        cancel(call);
      }
    });
    return call.result;
  }

  private synchronized void cancel(Call call) {
    if (listener != null && calls.contains(call)) {
      queue.add(tls -> {
        if (pending.remove(call.number) != null) {
          tls.cancel(call.number);
          synchronized (this) {
            calls.remove(call);
          }
        }
      });
      listener.wake();
    }
  }

  private void dispatch(NativeTls tls, Call call, byte[] data) {
    synchronized (this) {
      queuedBytes -= data.length;
      if (call.result.isDone()) {
        calls.remove(call);
        return;
      }
    }

    if (expired(call)) {
      fail(call, new TimeoutException("TLS request expired in queue"));
      return;
    }
    try {
      call.number = tls.send(call.peer, data);
      pending.put(call.number, call);
    } catch (IllegalArgumentException | RejectedExecutionException refusal) {
      fail(call, refusal);
    }
  }

  private void pump(NativeTls tls) {
    while (true) {
      @Nullable Consumer<NativeTls> turn;
      synchronized (this) {
        if (listener == null) {
          return;
        }
        turn = queue.poll();
      }
      if (turn != null) {
        turn.accept(tls);
      }

      // Alternate Java work and native I/O. Count time in the Java queue against the deadline.
      int delay = expire(tls);
      int wait;
      synchronized (this) {
        if (listener == null) {
          return;
        }
        wait = queue.isEmpty() ? delay : 0;
      }
      tls.next(wait).ifPresent(event -> deliver(tls, event));
    }
  }

  private static boolean expired(Call call) {
    return call.deadline - System.nanoTime() <= 0;
  }

  private int expire(NativeTls tls) {
    for (var call : pending.values()) {
      if (call.expiring) {
        continue;
      }
      long left = call.deadline - System.nanoTime();
      if (left > 0) {
        return Math.toIntExact(TimeUnit.NANOSECONDS.toMillis(left - 1) + 1);
      }

      // A canceled write can still own its request buffer. Let deliver
      // finish the stage once the native loop has released that copy.
      tls.expire(call.number);
      call.expiring = true;
    }
    return 60000;
  }

  private void deliver(NativeTls tls, Event event) {
    if (event.kind == Kind.REQUEST) {
      receive(tls, event.number, event.peer, event.data);
      return;
    }

    var call = pending.remove(event.number);
    if (call == null || !call.peer.equals(event.peer)) {
      throw new IllegalStateException("Unknown TLS call");
    }
    if (expired(call) || event.kind == Kind.TIMEOUT) {
      fail(call, new TimeoutException("TLS call timed out"));
    } else if (event.kind == Kind.AUTH) {
      fail(call, new SSLHandshakeException("TLS peer authentication failed"));
    } else if (event.kind == Kind.LOST) {
      fail(call, new IOException("Lost TLS connection"));
    } else {
      reply(call, event.data);
    }
  }

  private synchronized void reply(Call call, byte[] data) {
    if (data.length > BYTES - completingBytes) {
      fail(call, new IOException("TLS reply queue full"));
      return;
    }
    finish(call, data.length, () -> call.result.complete(data));
  }

  private void receive(NativeTls tls, long number, String sender, byte[] request) {
    int size = request.length;
    synchronized (this) {
      if (listener == null || deliveries >= LIMIT || size > BYTES - deliveredBytes) {
        tls.cancel(number);
        return;
      }
      deliveries++;
      deliveredBytes += size;
    }

    try {
      receiver
          .receive(sender, request)
          .whenComplete((bytes, failure) -> answer(number, size, failure == null ? bytes : null));
    } catch (RuntimeException refusal) {
      answer(number, size, null);
    }
  }

  private synchronized void answer(long number, int size, byte @Nullable [] data) {
    deliveries--;
    deliveredBytes -= size;

    if (listener == null || queue.size() >= 2 * LIMIT) {
      return;
    }

    if (data == null || data.length > NativeTls.MAX_PACKET || data.length > BYTES - queuedBytes) {
      queue.add(tls -> tls.cancel(number));
    } else {
      var copy = data.clone();
      queuedBytes += copy.length;
      queue.add(tls -> {
        synchronized (this) {
          queuedBytes -= copy.length;
        }
        tls.reply(number, copy);
      });
    }
    listener.wake();
  }

  private synchronized void stop(Throwable failure) {
    queue.clear();
    pending.clear();
    List.copyOf(calls).forEach(call -> fail(call, failure));
    stopped.complete(true);
  }

  private void fail(Call call, Throwable cause) {
    finish(call, 0, () -> call.result.completeExceptionally(cause));
  }

  // A caller's continuation can wait for another peer or close this registration.
  private synchronized void finish(Call call, int size, Runnable completion) {
    calls.remove(call);
    completions++;
    completingBytes += size;

    Thread.startVirtualThread(() -> {
      try {
        completion.run();
      } finally {
        synchronized (this) {
          completions--;
          completingBytes -= size;
        }
      }
    });
  }
}
