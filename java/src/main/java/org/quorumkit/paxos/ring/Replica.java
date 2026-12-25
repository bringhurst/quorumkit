package org.quorumkit.paxos.ring;

import static java.nio.charset.StandardCharsets.UTF_8;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.List;
import java.util.function.Supplier;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.internal.NativeHandle;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.paxos.LimitException;
import org.quorumkit.paxos.Paxos;
import org.quorumkit.paxos.Step;
import org.quorumkit.paxos.StoppedException;
import org.quorumkit.paxos.Store;
import org.quorumkit.paxos.StoreLease;

/// What if B loses power after saving Steve? A can repeat its first vote. B checks the path and
/// name on disk and forwards the same two votes to C. Pass every outgoing packet to the peer it
/// names. Apply outside effects only after matching the winning command to the request.
///
/// One platform thread owns this peer. A save, decoding or application failure closes the peer.
/// Reopen the last complete image after a crash. Keep the store and machine available until close.
///
/// @param <S> application state
/// @param <C> command type
/// @param <R> receipt type
@NullMarked
public final class Replica<S, C, R> implements AutoCloseable {
  // Operation numbers in java/native/paxos/ring/bridge.cpp.
  private static final int CREATE = 0;
  private static final int REOPEN = 1;
  private static final int PROPOSE = 2;
  private static final int RECEIVE = 3;
  private static final int RETRY = 4;
  private static final int MAX_RECORD_BYTES = 2048;

  private final Thread owner = Thread.currentThread();
  private final Unicast group;
  private final int peer;
  private final NativeHandle handle;
  private final Store store;
  private final StoreLease lease;
  private final StateMachine<S, C, R> machine;
  private S state;
  private Status status;
  private boolean running;
  private boolean closed;

  Replica(Unicast group, int peer, Store store, StateMachine<S, C, R> machine, boolean create)
      throws IOException {
    if (peer < 0 || peer >= group.size()) {
      throw new IllegalArgumentException("Peer outside the ring group");
    }

    this.group = group;
    this.peer = peer;
    this.store = store;
    this.machine = machine;
    state = machine.initialState();
    handle = NativeHandle.ring();
    try {
      lease = new StoreLease(store);
    } catch (IOException | RuntimeException | Error failure) {
      handle.close();
      throw failure;
    }

    try {
      var request = openRequest(group, store);
      var reply = call(handle, create ? CREATE : REOPEN, peer, request);
      status = save(store, reply);
    } catch (IOException | RuntimeException | Error failure) {
      release(handle, lease);
      throw failure;
    }
  }

  private static byte[] openRequest(Unicast group, Store store) throws IOException {
    var name = group.group().getBytes(UTF_8);
    var image = store.load();
    var bytes = image.orElseGet(() -> new byte[0]);
    if (bytes.length > MAX_RECORD_BYTES) {
      throw new IllegalStateException("Ring image too large");
    }

    var request = ByteBuffer.allocate(Integer.BYTES + name.length + 2 + bytes.length);
    request.putInt(name.length).put(name).put((byte) group.size());
    request.put((byte) (image.isPresent() ? 1 : 0)).put(bytes);
    return request.array();
  }

  /// {@return the path on disk and local voting and delivery progress}
  public Status status() {
    checkOpen();
    return status;
  }

  /// {@return the local state, which can lag the decision}
  public S readLocal() {
    checkOpen();
    return state;
  }

  /// Start a fresh ballot here. The first majority on the path votes. An earlier vote may decide
  /// which command goes around the ring. Check [Hop#applied] for the winning command.
  ///
  /// @param path distinct peer numbers starting here, voters first and then any relays
  /// @param command candidate for slot one, up to 1,024 bytes
  /// @return prepares or a decision in a one-peer group
  /// @throws IllegalArgumentException for an invalid path or oversized command
  /// @throws LimitException if no fresh ballot remains
  /// @throws IOException if saving the promise or vote failed
  public Hop<C, R> propose(List<Integer> path, C command) throws IOException {
    return event(PROPOSE, peer, () -> proposal(path, command));
  }

  private byte[] proposal(List<Integer> path, C command) {
    if (path.size() <= group.size() / 2 || path.size() > group.size() || path.getFirst() != peer) {
      throw new IllegalArgumentException("Start the voting path here with a majority");
    }

    var voters = new byte[path.size()];
    var seen = new boolean[group.size()];
    for (int i = 0; i < voters.length; ++i) {
      int voter = path.get(i);
      if (voter < 0 || voter >= group.size() || seen[voter]) {
        throw new IllegalArgumentException("Use distinct peers in this group");
      }
      seen[voter] = true;
      voters[i] = (byte) voter;
    }

    var name = machine.commands().encode(command);
    if (name.length > Paxos.MAX_COMMAND_BYTES) {
      throw new IllegalArgumentException("Ring command exceeds 1024 bytes");
    }
    var request = ByteBuffer.allocate(1 + voters.length + name.length);
    return request.put((byte) voters.length).put(voters).put(name).array();
  }

  /// Deliver a packet from an authenticated neighbor. Drop malformed packets and unexpected hops.
  ///
  /// @param sender immediate sender of this packet
  /// @param packet bytes for this peer
  /// @return the resulting hop and any new receipt
  /// @throws IOException if saving the promise or vote failed
  public Hop<C, R> receive(int sender, byte[] packet) throws IOException {
    checkOpen();
    if (packet.length > MAX_RECORD_BYTES) {
      return new Hop<>(0, List.of(), List.of(), List.of(), List.of());
    }
    return event(RECEIVE, sender, () -> packet);
  }

  /// The coordinator starts a new ballot for missing promises or repeats its first saved vote.
  /// Choose a new path with [#propose] if a neighbor stays offline.
  ///
  /// @return the next hop or an empty result when idle
  /// @throws LimitException if no fresh ballot remains
  /// @throws IOException if saving a promise failed
  public Hop<C, R> retry() throws IOException {
    return event(RETRY, peer, () -> new byte[0]);
  }

  private Hop<C, R> event(int operation, int sender, Supplier<byte[]> request) throws IOException {
    checkOpen();
    running = true;
    try {
      // A rejected path or an encoding failure leaves the peer usable.
      var bytes = request.get();
      ByteBuffer reply;
      try {
        reply = call(handle, operation, sender, bytes);
      } catch (LimitException refused) {
        throw refused;
      } catch (RuntimeException | Error failure) {
        stop();
        throw failure;
      }

      try {
        status = save(store, reply);
        return finish(reply);
      } catch (IOException | RuntimeException | Error failure) {
        stop();
        throw failure;
      }
    } finally {
      running = false;
    }
  }

  private static ByteBuffer call(NativeHandle handle, int operation, int sender, byte[] request) {
    var reply = handle.call(operation, sender, request);
    return switch (reply.get()) {
      case 0 -> reply;
      case 1 -> throw new LimitException(LimitException.Limit.BALLOTS);
      default -> throw new IllegalStateException("Unknown ring reply");
    };
  }

  private static Status save(Store store, ByteBuffer reply) throws IOException {
    var image = bytes(reply);
    if (image.length != 0) {
      // Every forward depends on this save, including a terminal voter's announcement.
      store.save(image);
    }
    return new Status(
        reply.getLong(), path(reply), reply.getLong(), reply.getInt(), reply.get() != 0);
  }

  private Hop<C, R> finish(ByteBuffer reply) {
    long ballot = reply.getLong();
    var route = path(reply);
    var passed = path(reply);
    var applied = new ArrayList<Step.Applied<C, R>>();
    for (int left = reply.getInt(); left > 0; --left) {
      long slot = reply.getLong();
      var command = machine.commands().decode(bytes(reply));
      var next = machine.apply(state, command);
      state = next.state();
      applied.add(new Step.Applied<>(slot, command, next.result()));
    }

    var outgoing = new ArrayList<Step.Packet>();
    for (int left = reply.getInt(); left > 0; --left) {
      outgoing.add(new Step.Packet(reply.get(), bytes(reply)));
    }
    return new Hop<>(ballot, route, passed, outgoing, applied);
  }

  private static byte[] bytes(ByteBuffer reply) {
    var bytes = new byte[reply.getInt()];
    reply.get(bytes);
    return bytes;
  }

  private static List<Integer> path(ByteBuffer reply) {
    var peers = new ArrayList<Integer>();
    for (byte peer : bytes(reply)) {
      peers.add((int) peer);
    }
    return peers;
  }

  private void checkOpen() {
    if (Thread.currentThread() != owner || running) {
      throw new IllegalStateException("Wrong thread or nested call");
    }
    if (closed) {
      throw new StoppedException();
    }
  }

  private static void release(NativeHandle handle, StoreLease lease) {
    try {
      handle.close();
    } finally {
      lease.close();
    }
  }

  private void stop() {
    closed = true;
    release(handle, lease);
  }

  /// Release the peer on its opening thread. The host keeps the store.
  @Override
  public void close() {
    if (!closed) {
      checkOpen();
      stop();
    }
  }
}
