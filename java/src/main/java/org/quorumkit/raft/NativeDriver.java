package org.quorumkit.raft;

import static java.lang.foreign.ValueLayout.ADDRESS;
import static java.lang.foreign.ValueLayout.JAVA_BYTE;
import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;
import static java.nio.charset.StandardCharsets.UTF_8;

import com.google.errorprone.annotations.CanIgnoreReturnValue;
import java.io.ByteArrayOutputStream;
import java.lang.foreign.Arena;
import java.lang.foreign.FunctionDescriptor;
import java.lang.foreign.Linker;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.SymbolLookup;
import java.lang.invoke.MethodHandle;
import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.List;
import java.util.Optional;
import org.jspecify.annotations.NullMarked;

/// One downcall runs one event. Copy the answer before the next call. This keeps application code,
/// exceptions and transport callbacks out of the native stack.
@NullMarked
final class NativeDriver implements AutoCloseable {
  // Operation numbers in bridge.cpp.
  enum Op {
    OPEN(0),
    TICK(1),
    SUBMIT(2),
    READ(3),
    CHECK_READ(4),
    CANCEL_READ(5),
    RECEIVE(6),
    COMPLETE(7),
    SNAPSHOT(8),
    VOTERS(9),
    TRANSFER(10),
    RESTART(11);

    final int code;

    Op(int code) {
      this.code = code;
    }
  }

  private static final SymbolLookup SYMBOLS = load();
  private static final MethodHandle CREATE = bind("create", FunctionDescriptor.of(ADDRESS));
  private static final MethodHandle CLOSE = bind("close", FunctionDescriptor.ofVoid(ADDRESS));
  private static final MethodHandle CALL =
      bind(
          "call",
          FunctionDescriptor.of(
              JAVA_LONG, ADDRESS, JAVA_INT, JAVA_LONG, ADDRESS, JAVA_LONG, ADDRESS));

  private static SymbolLookup load() {
    System.loadLibrary("quorumkit_java");
    return SymbolLookup.loaderLookup();
  }

  private static MethodHandle bind(String name, FunctionDescriptor signature) {
    var symbol = SYMBOLS.find("qk_java_" + name).orElseThrow();
    return Linker.nativeLinker().downcallHandle(symbol, signature);
  }

  private final Thread owner = Thread.currentThread();
  private final MemorySegment handle;
  private boolean closed;

  NativeDriver() {
    if (owner.isVirtual()) {
      throw new IllegalStateException("Run the driver on a platform thread");
    }

    try {
      handle = (MemorySegment) CREATE.invokeExact();
    } catch (Throwable failure) {
      throw new IllegalStateException(failure);
    }

    if (handle.equals(MemorySegment.NULL)) {
      throw new IllegalStateException("Could not allocate a replica");
    }
  }

  private void checkOwner() {
    if (Thread.currentThread() != owner || closed) {
      throw new IllegalStateException("Driver closed or called from another thread");
    }
  }

  @Override
  public void close() {
    checkOwner();
    closed = true;

    try {
      CLOSE.invokeExact(handle);
    } catch (Throwable failure) {
      throw new IllegalStateException(failure);
    }
  }

  /// The bridge owns the reply until the next call. A positive size counts response bytes. A
  /// negative size gives the length of a UTF-8 error message. Copy either before returning.
  Response call(long now, Op op, Request request) {
    checkOwner();

    try (var arena = Arena.ofConfined()) {
      var input = arena.allocateFrom(JAVA_BYTE, request.toByteArray());
      var output = arena.allocate(ADDRESS);
      long size;

      try {
        size = (long) CALL.invokeExact(handle, op.code, now, input, input.byteSize(), output);
      } catch (Throwable failure) {
        throw new IllegalStateException(failure);
      }

      if (size == 0) {
        throw new IllegalStateException("Native driver failed");
      }

      var bytes = output.get(ADDRESS, 0).reinterpret(Math.abs(size)).toArray(JAVA_BYTE);
      if (size < 0) {
        throw new IllegalStateException(new String(bytes, UTF_8));
      }

      return new Response(ByteBuffer.wrap(bytes));
    }
  }

  /// Write the fields that `java/native/bridge.cpp` reads for one operation. Integers use network
  /// byte order. A string carries its byte count and a final payload uses the rest.
  static final class Request extends ByteArrayOutputStream {
    @CanIgnoreReturnValue
    Request number(long value) {
      writeBytes(ByteBuffer.allocate(Long.BYTES).putLong(value).array());
      return this;
    }

    @CanIgnoreReturnValue
    Request count(int value) {
      writeBytes(ByteBuffer.allocate(Integer.BYTES).putInt(value).array());
      return this;
    }

    Request text(String value) {
      var bytes = value.getBytes(UTF_8);
      return count(bytes.length).payload(bytes);
    }

    @CanIgnoreReturnValue
    Request peers(List<String> peers) {
      count(peers.size());
      peers.forEach(this::text);
      return this;
    }

    @CanIgnoreReturnValue
    Request payload(byte[] bytes) {
      writeBytes(bytes);
      return this;
    }
  }

  /// Read the common header once. Leave the cursor at the first application event so the engine can
  /// apply commands in order and then dispatch the outgoing packets.
  static final class Response {
    final Cursor events;
    final int code;
    final String error;
    final long id;
    final byte[] reply;
    final Status status;
    final long deadline;

    private Response(ByteBuffer input) {
      events = new Cursor(input);
      code = events.tag();
      error = events.text();
      id = events.number();
      reply = events.bytes();
      status = events.status();
      deadline = events.number();
    }
  }

  static final class Cursor {
    private final ByteBuffer input;

    Cursor(ByteBuffer input) {
      this.input = input;
    }

    private Status status() {
      var role =
          switch (tag()) {
            case 0 -> Status.Role.FOLLOWER;
            case 1 -> Status.Role.CANDIDATE;
            case 2 -> Status.Role.LEADER;
            default -> throw new IllegalStateException("Unknown replica role");
          };

      return new Status(
          role,
          number(),
          Optional.of(text()).filter(s -> !s.isEmpty()),
          number(),
          number(),
          number(),
          number(),
          number(),
          tag() != 0,
          tag() != 0,
          tag() != 0,
          peers(),
          peers());
    }

    int tag() {
      return input.get();
    }

    int count() {
      return input.getInt();
    }

    long number() {
      return input.getLong();
    }

    byte[] bytes() {
      byte[] value = new byte[count()];
      input.get(value);
      return value;
    }

    String text() {
      return new String(bytes(), UTF_8);
    }

    private List<String> peers() {
      List<String> peers = new ArrayList<>();
      for (int left = count(); left > 0; left--) {
        peers.add(text());
      }

      return List.copyOf(peers);
    }
  }
}
