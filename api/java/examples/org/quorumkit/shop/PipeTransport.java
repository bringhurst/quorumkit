package org.quorumkit.shop;

import static java.nio.charset.StandardCharsets.UTF_8;

import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.EOFException;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.Set;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.CompletionStage;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.ExecutionException;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicLong;
import org.jspecify.annotations.NullMarked;
import org.jspecify.annotations.Nullable;
import org.quorumkit.raft.Transport;

/// How does B know which voter asked for a vote? The launcher assigns each process private pipes.
/// It takes the sender from the pipe and writes that name beside each packet. One run of cluster.py
/// owns the group, its three processes and all six pipes.
@NullMarked
public final class PipeTransport implements Transport, AutoCloseable {
  private record Call(String peer, long id) {}

  private static final Set<String> PEERS = Set.of("a", "b", "c");
  private final String local;
  private final DataInputStream input;
  private final DataOutputStream output;
  private final ExecutorService writer = Executors.newSingleThreadExecutor();
  private final AtomicLong sequence = new AtomicLong();
  private final AtomicBoolean bound = new AtomicBoolean();
  private final CompletableFuture<@Nullable Void> finished = new CompletableFuture<>();
  private final ConcurrentHashMap<Call, CompletableFuture<byte[]>> pending =
      new ConcurrentHashMap<>();

  public PipeTransport(String local, InputStream incoming, OutputStream outgoing) {
    if (!PEERS.contains(local)) {
      throw new IllegalArgumentException("Unknown voter");
    }

    this.local = local;
    input = new DataInputStream(incoming);
    output = new DataOutputStream(outgoing);
  }

  @Override
  public Registration bind(String group, String peer, Receiver receiver) {
    if (!group.equals("moon")
        || !local.equals(peer)
        || finished.isDone()
        || bound.getAndSet(true)) {
      throw new IllegalStateException("Unexpected route");
    }

    Thread.startVirtualThread(() -> read(receiver));
    return () -> finished.cancel(false);
  }

  @Override
  public CompletionStage<byte[]> send(String group, String from, String to, byte[] request) {
    if (!bound.get()
        || finished.isDone()
        || !group.equals("moon")
        || !from.equals(local)
        || !PEERS.contains(to)
        || to.equals(local)) {
      throw new IllegalArgumentException("Unexpected route");
    }

    var call = new Call(to, sequence.incrementAndGet());
    var result = new CompletableFuture<byte[]>();
    pending.put(call, result);
    write('Q', call, request);
    return result
        .orTimeout(1, TimeUnit.SECONDS)
        .whenComplete((reply, failure) -> pending.remove(call));
  }

  /// Stay up to send the commit to the last follower. The launcher stops us after all three
  /// reports.
  public void report(String name) throws InterruptedException, ExecutionException {
    write('D', new Call(local, 0), name.getBytes(UTF_8));
    finished.get();
  }

  // Keep all blocking writes off the replica's event thread.
  private void write(char kind, Call call, byte[] data) {
    writer.execute(() -> {
      try {
        output.writeByte(kind);
        output.writeByte(call.peer().charAt(0));
        output.writeLong(call.id());
        output.writeInt(data.length);
        output.write(data);
        output.flush();
      } catch (IOException failure) {
        finished.completeExceptionally(failure);
      }
    });
  }

  private void read(Receiver receiver) {
    try {
      while (!finished.isDone()) {
        int kind = input.readUnsignedByte();
        var call = new Call(Character.toString(input.readUnsignedByte()), input.readLong());
        int size = input.readInt();

        if (kind == 'S' && call.peer().equals("-") && call.id() == 0 && size == 0) {
          finished.complete(null);
          return;
        }

        if (size < 0
            || size > 1024 * 1024
            || !PEERS.contains(call.peer())
            || local.equals(call.peer())) {
          throw new IOException("Bad packet from launcher");
        }

        byte[] data = input.readNBytes(size);
        if (finished.isDone()) {
          return;
        }

        if (data.length != size) {
          throw new EOFException();
        }

        if (kind == 'Q') {
          receiver
              .receive(call.peer(), data)
              .whenComplete((reply, failure) -> {
                if (failure == null && !finished.isDone()) {
                  write('R', call, reply);
                }
              });
        } else if (kind == 'R') {
          var result = pending.remove(call);
          if (result != null) {
            result.complete(data);
          }
        } else {
          throw new IOException("Unknown message from launcher");
        }
      }
    } catch (IOException | RuntimeException failure) {
      finished.completeExceptionally(failure);
    }
  }

  @Override
  public void close() {
    finished.cancel(false);
    writer.close();
    pending.values().forEach(result -> result.cancel(false));
  }
}
