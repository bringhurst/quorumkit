package org.quorumkit.paxos.internal;

import static java.nio.charset.StandardCharsets.UTF_8;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.function.Function;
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

/// Can we tell Alice she won before Java saves Steve? Each native call stages a complete image.
/// Publish it before applying the winner or releasing a packet. A failed step closes the handle.
///
/// @param <S> application state
/// @param <C> command type
/// @param <R> receipt type
/// @param <T> protocol's local status
@NullMarked
public final class DrawingHost<S, C, R, T> implements AutoCloseable {
  /// Largest image or packet in either drawing format.
  public static final int MAX_RECORD_BYTES = 2048;

  private static final int CREATE = 0;
  private static final int REOPEN = 1;

  private final Thread owner = Thread.currentThread();
  private final NativeHandle handle;
  private final Store store;
  private final StoreLease lease;
  private final StateMachine<S, C, R> machine;
  private final Function<ByteBuffer, T> progress;
  private S state;
  private T status;
  private boolean running;
  private boolean closed;

  /// Take the disk lease before reading a promise. A reopened learner starts empty.
  ///
  /// @param group name of this drawing
  /// @param counts fixed voting policy in the bridge's byte order
  /// @param peer voter number
  /// @param store disk for this voter
  /// @param machine deterministic application rule
  /// @param create whether to require an empty store
  /// @param bridge native handle factory for this protocol
  /// @param progress reader for the protocol's status fields
  /// @throws IOException if opening or saving the disk failed
  public DrawingHost(
      String group,
      byte[] counts,
      int peer,
      Store store,
      StateMachine<S, C, R> machine,
      boolean create,
      Supplier<NativeHandle> bridge,
      Function<ByteBuffer, T> progress)
      throws IOException {
    this.store = store;
    this.machine = machine;
    this.progress = progress;
    state = machine.initialState();
    handle = bridge.get();
    try {
      lease = new StoreLease(store);
    } catch (IOException | RuntimeException | Error failure) {
      handle.close();
      throw failure;
    }

    try {
      var request = openRequest(group, counts, store);
      var reply = call(handle, create ? CREATE : REOPEN, peer, request);
      save(store, reply);
      status = progress.apply(reply);
    } catch (IOException | RuntimeException | Error failure) {
      release(handle, lease);
      throw failure;
    }
  }

  private static byte[] openRequest(String group, byte[] counts, Store store) throws IOException {
    var name = group.getBytes(UTF_8);
    var image = store.load();
    var bytes = image.orElseGet(() -> new byte[0]);
    if (bytes.length > MAX_RECORD_BYTES) {
      throw new IllegalStateException("Drawing image too large");
    }

    var request =
        ByteBuffer.allocate(Integer.BYTES + name.length + counts.length + 1 + bytes.length);
    request.putInt(name.length).put(name).put(counts);
    request.put((byte) (image.isPresent() ? 1 : 0)).put(bytes);
    return request.array();
  }

  /// {@return the last completed step's status}
  public T status() {
    checkOpen();
    return status;
  }

  /// {@return the application state on this peer}
  public S readLocal() {
    checkOpen();
    return state;
  }

  /// Encode a command inside the event's reentry guard.
  ///
  /// @param command applicant's proposal
  /// @return the command bytes
  public byte[] encode(C command) {
    var bytes = machine.commands().encode(command);
    if (bytes.length > Paxos.MAX_COMMAND_BYTES) {
      throw new IllegalArgumentException("Drawing command exceeds 1024 bytes");
    }
    return bytes;
  }

  /// Process one call on the owner thread. Keep the guard through encoding, saving and delivery.
  ///
  /// @param <E> protocol's event result
  /// @param operation bridge operation number
  /// @param argument sender or round number
  /// @param request encoder for this operation
  /// @param finish reader for the rest of the reply
  /// @return the decoded result
  /// @throws IOException if saving the image failed
  public <E> E event(
      int operation, long argument, Supplier<byte[]> request, Function<ByteBuffer, E> finish)
      throws IOException {
    checkOpen();
    running = true;
    try {
      // Rejecting the input before the downcall leaves the peer usable.
      var bytes = request.get();
      ByteBuffer reply;
      try {
        reply = call(handle, operation, argument, bytes);
      } catch (LimitException refused) {
        throw refused;
      } catch (RuntimeException | Error failure) {
        stop();
        throw failure;
      }

      try {
        save(store, reply);
        status = progress.apply(reply);
        return finish.apply(reply);
      } catch (IOException | RuntimeException | Error failure) {
        stop();
        throw failure;
      }
    } finally {
      running = false;
    }
  }

  private static ByteBuffer call(
      NativeHandle handle, int operation, long argument, byte[] request) {
    var reply = handle.call(operation, argument, request);
    return switch (reply.get()) {
      case 0 -> reply;
      case 1 -> throw new LimitException(LimitException.Limit.BALLOTS);
      default -> throw new IllegalStateException("Unknown drawing reply");
    };
  }

  private static void save(Store store, ByteBuffer reply) throws IOException {
    var image = bytes(reply);
    if (image.length != 0) {
      store.save(image);
    }
  }

  /// Apply a decision and collect the packets after the save. See `WriteDrawing` in the bridge.
  ///
  /// @param reply remaining bytes after any protocol fields
  /// @return outgoing packets and applied commands, with no slot assignment
  public Step<C, R> finish(ByteBuffer reply) {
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
    return new Step<>(0, outgoing, applied);
  }

  private static byte[] bytes(ByteBuffer reply) {
    var bytes = new byte[reply.getInt()];
    reply.get(bytes);
    return bytes;
  }

  /// Reject a nested call, another thread or a closed handle before processing input.
  public void checkOpen() {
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
