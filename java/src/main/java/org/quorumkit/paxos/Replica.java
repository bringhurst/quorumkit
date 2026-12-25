package org.quorumkit.paxos;

import static java.nio.charset.StandardCharsets.UTF_8;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.HashSet;
import java.util.List;
import java.util.Optional;
import java.util.Set;
import java.util.function.Supplier;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.internal.NativeHandle;
import org.quorumkit.machine.StateMachine;

/// Can the next leader tell whether the shop sold Steve? A promise names the saved till and every
/// vote above it. The leader recovers the till and fills gaps before assigning new orders.
///
/// One platform thread owns this peer. Each call finishes its writes and applies any newly learned
/// prefix before returning packets to the host. Keep callbacks out of the replica until the call
/// returns. Reopen from the same store after a write, codec or application failure.
///
/// @param <S> application state
/// @param <C> command type
/// @param <R> receipt type
@NullMarked
public final class Replica<S, C, R> implements AutoCloseable {
  // Operation numbers in java/native/paxos/bridge.cpp.
  private static final int CREATE = 0;
  private static final int PREPARE = 1;
  private static final int SUBMIT = 2;
  private static final int RECEIVE = 3;
  private static final int RETRY = 4;
  private static final int REOPEN = 5;
  private static final int READ = 6;
  private static final int CREATE_WITH_CHECKPOINTS = 7;
  private static final int REOPEN_WITH_CHECKPOINTS = 8;
  private static final int SAVE_CHECKPOINT = 9;
  private static final int CATCH_UP = 10;

  private final Thread owner = Thread.currentThread();
  private final NativeHandle handle;
  private final Paxos group;
  private final int peer;
  private final Set<ReadBarrier> markers = new HashSet<>();
  private final Store store;
  private final StoreLease lease;
  private final StateMachine<S, C, R> machine;
  private S state;
  private Status status;
  private boolean running;
  private boolean closed;

  Replica(Paxos group, int peer, Store store, StateMachine<S, C, R> machine, boolean create)
      throws IOException {
    if (peer < 0 || peer >= group.size()) {
      throw new IllegalArgumentException("Peer outside the group");
    }

    if (group.checkpointFormat().isPresent() && machine.snapshots().isEmpty()) {
      throw new IllegalArgumentException("Give the checkpoint group a state codec");
    }

    this.group = group;
    this.peer = peer;
    this.store = store;
    this.machine = machine;
    state = machine.initialState();
    handle = NativeHandle.paxos();
    try {
      lease = new StoreLease(store);
    } catch (IOException | RuntimeException | Error failure) {
      handle.close();
      throw failure;
    }

    try {
      var request = openRequest(group, store);
      int operation;
      if (group.checkpointFormat().isPresent()) {
        operation = create ? CREATE_WITH_CHECKPOINTS : REOPEN_WITH_CHECKPOINTS;
      } else {
        operation = create ? CREATE : REOPEN;
      }

      var reply = call(handle, operation, peer, request);
      var image = bytes(reply);
      if (image.length != 0) {
        store.save(image);
      }
      status = readStatus(group, reply);
      restore(reply);
    } catch (IOException | RuntimeException | Error failure) {
      release(handle, lease);
      throw failure;
    }
  }

  private static void release(NativeHandle handle, StoreLease lease) {
    try {
      handle.close();
    } finally {
      lease.close();
    }
  }

  private static byte[] openRequest(Paxos group, Store store) throws IOException {
    var name = group.group().getBytes(UTF_8);
    var format = group.checkpointFormat().map(value -> value.getBytes(UTF_8));
    var image = store.load();
    var bytes = image.orElseGet(() -> new byte[0]);
    int limit = format.isPresent() ? Paxos.MAX_GENERATION_BYTES : Paxos.MAX_IMAGE_BYTES;
    if (bytes.length > limit) {
      throw new IllegalStateException("Paxos image exceeds the log limit");
    }

    int extra = format.map(value -> Integer.BYTES + value.length).orElse(0);
    var request =
        ByteBuffer.allocate(
            Integer.BYTES + name.length + 3 * Long.BYTES + extra + 1 + bytes.length);
    request.putInt(name.length).put(name);
    request.putLong(group.size()).putLong(group.prepareCount()).putLong(group.acceptCount());
    format.ifPresent(value -> request.putInt(value.length).put(value));
    request.put((byte) (image.isPresent() ? 1 : 0)).put(bytes);
    return request.array();
  }

  /// {@return local ballot and replay progress}
  public Status status() {
    checkOpen();
    return status;
  }

  /// {@return the last locally applied state, which may lag the chosen log}
  public S readLocal() {
    checkOpen();
    return state;
  }

  /// Save the current state and all its receipts. Close the slots through [Status#delivered]. The
  /// store also saves this peer's own promise and any votes above the cut. Finish pending reads
  /// first. A checkpoint drops the tickets it covers.
  ///
  /// @return the new cut, unchanged if there was nothing to save
  /// @throws IllegalStateException if the group uses a full log
  /// @throws IllegalArgumentException if the state exceeds [Paxos#MAX_STATE_BYTES]
  /// @throws IOException if saving the checkpoint failed
  public long saveCheckpoint() throws IOException {
    checkOpen();
    if (group.checkpointFormat().isEmpty()) {
      throw new IllegalStateException("Choose checkpoint storage when creating the group");
    }
    if (status.cut() == status.delivered()) {
      return status.cut();
    }

    event(
        SAVE_CHECKPOINT,
        0,
        () -> {
          var encoded = machine.snapshots().orElseThrow().encode(state);
          if (encoded.length > Paxos.MAX_STATE_BYTES) {
            throw new IllegalArgumentException("Paxos checkpoint exceeds 8 MiB");
          }
          return encoded;
        });
    return status.cut();
  }

  /// Start a fresh ballot. Wait for [Status.Phase#LEADER] before submitting an order.
  ///
  /// @return packets and any results recovered in this step
  /// @throws LimitException if no higher local ballot remains
  /// @throws IOException if the promise or a recovered vote could not be saved
  public Step<C, R> prepare() throws IOException {
    return event(PREPARE, 0, () -> new byte[0]);
  }

  /// Assign the next slot. A receipt requires a matching command in [Step#applied].
  ///
  /// @param command order to replicate
  /// @return the assigned slot, outgoing packets and any newly applied commands
  /// @throws IllegalArgumentException if the order exceeds [Paxos#MAX_COMMAND_BYTES]
  /// @throws LimitException if the live window is full or the leader has used [Long#MAX_VALUE]
  /// @throws IllegalStateException if this peer has no prepared ballot
  /// @throws IOException if the local vote could not be saved
  public Step<C, R> submit(C command) throws IOException {
    if (status().phase() != Status.Phase.LEADER) {
      throw new IllegalStateException("Prepare a ballot before submitting commands");
    }

    return event(
        SUBMIT,
        0,
        () -> {
          var bytes = machine.commands().encode(command);
          if (bytes.length > Paxos.MAX_COMMAND_BYTES) {
            throw new IllegalArgumentException("Paxos command exceeds 1024 bytes");
          }
          return bytes;
        });
  }

  /// Start a fresh read on a prepared leader. Save [Step#startedRead] and handle every packet and
  /// applied order. A single voter can apply the marker in this step. A later leader can also
  /// recover it. Use [#readThrough] to check the exact ticket before answering the caller.
  ///
  /// @return the new ticket and the results of this step
  /// @throws LimitException if the live window is full or the leader has used [Long#MAX_VALUE]
  /// @throws IllegalStateException if this peer has no prepared ballot
  /// @throws IOException if saving the marker failed
  public Step<C, R> beginReadBarrier() throws IOException {
    if (status().phase() != Status.Phase.LEADER) {
      throw new IllegalStateException("Prepare a ballot before starting a read");
    }

    return event(READ, 0, () -> new byte[0]);
  }

  /// Capture the current state once this learner has applied the exact marker. The result covers
  /// every order completed before the ticket was issued. Start a new barrier after each new read
  /// request. A ticket from a previous request can give a stale answer.
  ///
  /// @param ticket marker issued for the pending read
  /// @return state through the marker, or empty if the marker has not applied here or lost its slot
  /// @throws IllegalArgumentException if the ticket belongs to another group
  public Optional<ReadResult<S>> readThrough(ReadBarrier ticket) {
    checkOpen();
    if (!group.group().equals(ticket.group())) {
      throw new IllegalArgumentException("Ticket from another Paxos group");
    }

    return markers.contains(ticket)
        ? Optional.of(new ReadResult<>(ticket, status.delivered(), state))
        : Optional.empty();
  }

  /// Deliver a single packet. The transport authenticates the peer before calling this method.
  ///
  /// @param sender authenticated source peer number
  /// @param packet bytes from [Step.Packet#bytes]
  /// @return outgoing replies and any orders now ready in slot order
  /// @throws IOException if the reply required a write that failed
  public Step<C, R> receive(int sender, byte[] packet) throws IOException {
    checkOpen();
    if (packet.length > group.packetLimit()) {
      return new Step<>(0, List.of(), List.of());
    }
    return event(RECEIVE, sender, () -> packet);
  }

  /// Ask another peer for the next gap in the applied log. Only a leader answers. Deliver its
  /// decisions or checkpoint pages through [#receive]. Ask again after progress or a timeout. Use
  /// [#retry] for a lost checkpoint page. A new request cancels that download.
  ///
  /// @param source peer to ask for up to 256 decisions or a checkpoint
  /// @return the request, or an empty step at the last legal slot
  /// @throws IllegalArgumentException if the source is outside this group or names this peer
  /// @throws IllegalStateException if this peer is preparing or leading
  /// @throws LimitException if the live window needs a local checkpoint
  /// @throws IOException if the driver call fails
  public Step<C, R> catchUp(int source) throws IOException {
    checkOpen();
    if (source < 0 || source >= group.size() || source == peer) {
      throw new IllegalArgumentException("Expected another Paxos peer");
    }
    if (status.phase() != Status.Phase.FOLLOWER) {
      throw new IllegalStateException("Only a follower can ask for decisions");
    }

    return event(CATCH_UP, source, () -> new byte[0]);
  }

  /// A leader repeats missing accepts and decisions, up to 256 slots and 1 MiB per batch. While
  /// [Step#more] is true, send the outgoing packets and call this method again.
  ///
  /// A proposer waiting for promises starts a fresh ballot. After a quorum answers it retries any
  /// missing pages of votes or checkpoint bytes. Use [#prepare] to change sources during takeover.
  /// A follower repeats a checkpoint page request from [#catchUp] if one is in flight.
  ///
  /// @return packets and results from the retry, or an empty step on an idle follower
  /// @throws LimitException if a fresh prepare needs a higher ballot than this peer can use
  /// @throws IOException if the new ballot could not be saved
  public Step<C, R> retry() throws IOException {
    return event(RETRY, 0, () -> new byte[0]);
  }

  private Step<C, R> event(int operation, int sender, Supplier<byte[]> request) throws IOException {
    checkOpen();
    running = true;
    try {
      // A codec or size check can reject an order before the driver sees it.
      var bytes = request.get();
      return admitted(operation, sender, bytes);
    } finally {
      running = false;
    }
  }

  // The leading byte in java/native/paxos/bridge.cpp separates a full reply from a refusal.
  private static ByteBuffer call(NativeHandle handle, int operation, int sender, byte[] request) {
    var reply = handle.call(operation, sender, request);
    return switch (reply.get()) {
      case 0 -> reply;
      case 1 -> throw new LimitException(LimitException.Limit.BALLOTS);
      case 2 -> throw new LimitException(LimitException.Limit.SLOTS);
      default -> throw new IllegalStateException("Unknown Paxos reply");
    };
  }

  private Step<C, R> admitted(int operation, int sender, byte[] request) throws IOException {
    ByteBuffer reply;
    try {
      reply = call(handle, operation, sender, request);
    } catch (LimitException refused) {
      throw refused;
    } catch (RuntimeException | Error failure) {
      stop();
      throw failure;
    }

    try {
      var image = bytes(reply);
      if (image.length != 0) {
        // The native call staged the whole step. Publish nothing until its last write survives.
        store.save(image);
      }

      long previousCut = status.cut();
      status = readStatus(group, reply);
      restore(reply);
      if (status.cut() > previousCut) {
        markers.removeIf(marker -> marker.slot() <= status.cut());
      }

      long slot = reply.getLong();
      boolean more = reply.get() != 0;
      long readSlot = reply.getLong();
      Optional<ReadBarrier> started =
          readSlot == 0
              ? Optional.empty()
              : Optional.of(new ReadBarrier(group.group(), readSlot, reply.getLong()));

      var applied = new ArrayList<Step.Applied<C, R>>();
      var barriers = new ArrayList<ReadBarrier>();
      for (int left = reply.getInt(); left > 0; left--) {
        long position = reply.getLong();
        switch (reply.get()) {
          case 0 -> {
            /* A hole has no effect on the till. */
          }
          case 1 -> {
            C command = machine.commands().decode(bytes(reply));
            var next = machine.apply(state, command);
            state = next.state();
            applied.add(new Step.Applied<>(position, command, next.result()));
          }
          case 2 -> barriers.add(new ReadBarrier(group.group(), position, reply.getLong()));
          default -> throw new IllegalStateException("Unknown Paxos entry");
        }
      }
      markers.addAll(barriers);

      var outgoing = new ArrayList<Step.Packet>();
      for (int left = reply.getInt(); left > 0; left--) {
        outgoing.add(new Step.Packet(Math.toIntExact(reply.getLong()), bytes(reply)));
      }
      return new Step<>(slot, outgoing, applied, more, started, barriers);
    } catch (IOException | RuntimeException | Error failure) {
      stop();
      throw failure;
    }
  }

  // A transferred checkpoint can unlock decisions waiting behind the gap.
  // Restore the till before handing the first of those orders to the machine.
  private void restore(ByteBuffer reply) {
    if (group.checkpointFormat().isPresent() && reply.get() != 0) {
      state = machine.snapshots().orElseThrow().decode(bytes(reply));
    }
  }

  private static Status readStatus(Paxos group, ByteBuffer reply) {
    var phase =
        switch (reply.get()) {
          case 0 -> Status.Phase.FOLLOWER;
          case 1 -> Status.Phase.PREPARING;
          case 2 -> Status.Phase.LEADER;
          default -> throw new IllegalStateException("Unknown Paxos phase");
        };
    long ballot = reply.getLong();
    long promised = reply.getLong();
    long delivered = reply.getLong();
    long cut = group.checkpointFormat().isPresent() ? reply.getLong() : 0;
    return new Status(phase, ballot, promised, delivered, cut);
  }

  private static byte[] bytes(ByteBuffer reply) {
    var bytes = new byte[reply.getInt()];
    reply.get(bytes);
    return bytes;
  }

  private void checkOpen() {
    if (Thread.currentThread() != owner || running) {
      throw new IllegalStateException("Wrong thread or nested call");
    }
    if (closed) {
      throw new StoppedException();
    }
  }

  private void stop() {
    closed = true;
    release(handle, lease);
  }

  /// Release the native peer on its opening thread. The caller keeps the store.
  @Override
  public void close() {
    if (!closed) {
      checkOpen();
      stop();
    }
  }
}
