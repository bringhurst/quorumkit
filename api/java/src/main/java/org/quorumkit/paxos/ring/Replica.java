package org.quorumkit.paxos.ring;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.List;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.internal.NativeHandle;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.paxos.LimitException;
import org.quorumkit.paxos.Store;
import org.quorumkit.paxos.internal.DrawingHost;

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
  // Operation numbers in api/java/native/paxos/ring/bridge.cpp.
  private static final int PROPOSE = 2;
  private static final int RECEIVE = 3;
  private static final int RETRY = 4;

  private final Unicast group;
  private final int peer;
  private final DrawingHost<S, C, R, Status> host;

  Replica(Unicast group, int peer, Store store, StateMachine<S, C, R> machine, boolean create)
      throws IOException {
    if (peer < 0 || peer >= group.size()) {
      throw new IllegalArgumentException("Peer outside the ring group");
    }

    this.group = group;
    this.peer = peer;
    host =
        new DrawingHost<>(
            group.group(),
            new byte[] {(byte) group.size()},
            peer,
            store,
            machine,
            create,
            NativeHandle::ring,
            Replica::progress);
  }

  private static Status progress(ByteBuffer reply) {
    return new Status(
        reply.getLong(), path(reply), reply.getLong(), reply.getInt(), reply.get() != 0);
  }

  /// {@return the path on disk and local voting and delivery progress}
  public Status status() {
    return host.status();
  }

  /// {@return the local state, which can lag the decision}
  public S readLocal() {
    return host.readLocal();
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
    return host.event(PROPOSE, peer, () -> proposal(path, command), this::finish);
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

    var name = host.encode(command);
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
    host.checkOpen();
    if (packet.length > DrawingHost.MAX_RECORD_BYTES) {
      return new Hop<>(0, List.of(), List.of(), List.of(), List.of());
    }
    return host.event(RECEIVE, sender, () -> packet, this::finish);
  }

  /// The coordinator starts a new ballot for missing promises or repeats its first saved vote.
  /// Choose a new path with [#propose] if a neighbor stays offline.
  ///
  /// @return the next hop or an empty result when idle
  /// @throws LimitException if no fresh ballot remains
  /// @throws IOException if saving a promise failed
  public Hop<C, R> retry() throws IOException {
    return host.event(RETRY, peer, () -> new byte[0], this::finish);
  }

  private Hop<C, R> finish(ByteBuffer reply) {
    long ballot = reply.getLong();
    var route = path(reply);
    var passed = path(reply);
    var step = host.finish(reply);
    return new Hop<>(ballot, route, passed, step.outgoing(), step.applied());
  }

  private static List<Integer> path(ByteBuffer reply) {
    var peers = new ArrayList<Integer>();
    for (int left = reply.getInt(); left > 0; --left) {
      peers.add((int) reply.get());
    }
    return peers;
  }

  /// Release the peer on its opening thread. The host keeps the store.
  @Override
  public void close() {
    host.close();
  }
}
