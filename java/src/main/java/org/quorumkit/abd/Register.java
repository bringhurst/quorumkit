package org.quorumkit.abd;

import static java.nio.charset.StandardCharsets.UTF_8;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.Optional;
import java.util.function.Supplier;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.internal.NativeHandle;
import org.quorumkit.machine.Codec;

/// Can Bo go home after seeing Steve at just one door? Keep sending the packets in [Step#outgoing]
/// until [Step#read] has an answer. Each call runs on the platform thread that opened the register.
/// Deliver packets from other peers even while a local call waits. Retry when the host timer fires.
///
/// A save or decode failure closes the handle. Reopen from the latest durable image and treat the
/// interrupted write as having an unknown outcome. A new write can replace another customer's name.
///
/// @param <T> type of the stored value
@NullMarked
public final class Register<T> implements AutoCloseable {
  // Operation numbers in java/native/abd/bridge.cpp.
  private static final int CREATE = 0;
  private static final int REOPEN = 1;
  private static final int READ = 2;
  private static final int WRITE = 3;
  private static final int RECEIVE = 4;
  private static final int RETRY = 5;
  private static final int MAX_VALUE = 65536;

  private final Thread owner = Thread.currentThread();
  private final Abd group;
  private final int peer;
  private final Store store;
  private final Codec<T> codec;
  private final NativeHandle handle;
  private Status status;
  private boolean running;
  private boolean closed;

  Register(Abd group, int peer, Store store, T initial, Codec<T> codec, boolean create)
      throws IOException {
    if (peer < 0 || peer >= group.size()) {
      throw new IllegalArgumentException("Peer outside the register group");
    }

    this.group = group;
    this.peer = peer;
    this.store = store;
    this.codec = codec;

    store.acquire();
    try {
      handle = NativeHandle.abd();
    } catch (RuntimeException | Error failure) {
      store.release();
      throw failure;
    }

    try {
      var request = openRequest(group, store, encode(codec, initial));
      var reply = handle.call(create ? CREATE : REOPEN, peer, request);
      save(store, reply);
      status = readStatus(peer, reply);
    } catch (IOException | RuntimeException | Error failure) {
      try {
        handle.close();
      } finally {
        store.release();
      }
      throw failure;
    }
  }

  private static byte[] openRequest(Abd group, Store store, byte[] value) throws IOException {
    var name = group.group().getBytes(UTF_8);
    var format = group.encoding().getBytes(UTF_8);
    var image = store.load();
    var disk = image.map(Store.Image::bytes).orElseGet(() -> new byte[0]);

    int header = 3 * Integer.BYTES + 2 * Long.BYTES + name.length + value.length + format.length;
    int saved = image.isPresent() ? Long.BYTES + Integer.BYTES + disk.length : 0;

    var request = ByteBuffer.allocate(Math.addExact(header, saved));
    request.putInt(name.length).put(name).putLong(group.size());
    request.putLong(group.writer().orElse(-1));
    request.putInt(value.length).put(value).putInt(format.length).put(format);
    if (image.isPresent()) {
      request.putLong(image.orElseThrow().generation()).putInt(disk.length).put(disk);
    }
    return request.array();
  }

  private static <T> byte[] encode(Codec<T> codec, T value) {
    var bytes = codec.encode(value);
    if (bytes.length > MAX_VALUE) {
      throw new IllegalArgumentException("Register values can occupy at most 65536 bytes");
    }
    return bytes;
  }

  /// {@return local progress and the tag on this peer's disk}
  public Status status() {
    checkOpen();
    return status;
  }

  /// Reserve a request number and query the servers.
  ///
  /// @return the first step, possibly including the answer
  /// @throws IllegalStateException if this peer already has a caller
  /// @throws IOException if the reservation could not be saved
  public Step<T> beginRead() throws IOException {
    checkIdle();
    return event(READ, 0, () -> new byte[0]);
  }

  /// A sole writer reserves a new version immediately. In a multi-writer group the first step
  /// queries a majority. Wait for [Step#written] before sending a receipt.
  ///
  /// @param value new contents, up to 65,536 encoded bytes
  /// @return the first step, possibly including the receipt
  /// @throws IllegalStateException if the caller is busy or this peer cannot write
  /// @throws IOException if the pair could not be saved
  public Step<T> beginWrite(T value) throws IOException {
    checkIdle();
    if (group.writer().orElse(peer) != peer) {
      throw new IllegalStateException("Only the designated writer can change the sign");
    }

    return event(WRITE, 0, () -> encode(codec, value));
  }

  /// Deliver one message from a peer in this group. The transport authenticates the sender.
  ///
  /// @param sender peer that sent the packet
  /// @param packet complete body from [Step.Packet#bytes]
  /// @return outgoing messages and any local result
  /// @throws IOException if the disk could not save a new pair
  public Step<T> receive(int sender, byte[] packet) throws IOException {
    return event(RECEIVE, sender, () -> packet);
  }

  /// Repeat the current request with the same number and candidate.
  ///
  /// @return packets for missing peers, empty when idle
  /// @throws IOException if the store fails
  public Step<T> retry() throws IOException {
    return event(RETRY, 0, () -> new byte[0]);
  }

  private Step<T> event(int operation, int sender, Supplier<byte[]> request) throws IOException {
    checkOpen();
    running = true;
    try {
      // A codec can reject a value before the driver has admitted it.
      var bytes = request.get();

      try {
        var reply = handle.call(operation, sender, bytes);
        save(store, reply);
        status = readStatus(peer, reply);
        return readStep(reply);
      } catch (IOException | RuntimeException | Error failure) {
        release();
        throw failure;
      }
    } finally {
      running = false;
    }
  }

  private static void save(Store store, ByteBuffer reply) throws IOException {
    long generation = reply.getLong();
    if (generation != 0) {
      store.save(new Store.Image(generation, bytes(reply)));
    }
  }

  private static Status readStatus(int peer, ByteBuffer reply) {
    var local = tag(reply);
    var phase =
        switch (reply.get()) {
          case 0 -> Status.Phase.IDLE;
          case 1 -> Status.Phase.QUERY;
          case 2 -> Status.Phase.COPY;
          default -> throw new IllegalStateException("Unknown register phase");
        };
    return new Status(local, phase, request(peer, reply));
  }

  private Step<T> readStep(ByteBuffer reply) {
    var started = request(peer, reply);
    int kind = reply.get();
    if (kind < 0 || kind > 2) {
      throw new IllegalStateException("Unknown register result");
    }

    Optional<ReadResult<T>> read =
        kind == 1
            ? Optional.of(
                new ReadResult<>(
                    request(peer, reply).orElseThrow(), tag(reply), codec.decode(bytes(reply))))
            : Optional.empty();
    Optional<WriteReceipt> written =
        kind == 2
            ? Optional.of(new WriteReceipt(request(peer, reply).orElseThrow(), tag(reply)))
            : Optional.empty();

    var outgoing = new ArrayList<Step.Packet>();
    for (int left = reply.getInt(); left > 0; left--) {
      outgoing.add(new Step.Packet(Math.toIntExact(reply.getLong()), bytes(reply)));
    }
    return new Step<>(started, outgoing, read, written);
  }

  private static Optional<Request> request(int peer, ByteBuffer reply) {
    long sequence = reply.getLong();
    return sequence == 0 ? Optional.empty() : Optional.of(new Request(peer, sequence));
  }

  private static Tag tag(ByteBuffer reply) {
    return new Tag(reply.getLong(), Math.toIntExact(reply.getLong()));
  }

  private static byte[] bytes(ByteBuffer reply) {
    var bytes = new byte[reply.getInt()];
    reply.get(bytes);
    return bytes;
  }

  private void checkIdle() {
    if (status().pending().isPresent()) {
      throw new IllegalStateException("A register call is already pending");
    }
  }

  private void checkOpen() {
    if (owner != Thread.currentThread() || running || closed) {
      throw new IllegalStateException("Wrong thread, nested call or closed register");
    }
  }

  private void release() {
    closed = true;
    try {
      handle.close();
    } finally {
      store.release();
    }
  }

  /// Close the peer on its opening thread. The host keeps the disk.
  @Override
  public void close() {
    if (!closed) {
      checkOpen();
      release();
    }
  }
}
