package org.quorumkit.transport;

import static java.lang.foreign.ValueLayout.ADDRESS;
import static java.lang.foreign.ValueLayout.JAVA_BYTE;
import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;
import static java.nio.charset.StandardCharsets.UTF_8;

import java.lang.foreign.Arena;
import java.lang.foreign.FunctionDescriptor;
import java.lang.foreign.Linker;
import java.lang.foreign.MemoryLayout;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.SymbolLookup;
import java.lang.invoke.MethodHandle;
import java.nio.charset.CharacterCodingException;
import java.util.Optional;
import java.util.concurrent.RejectedExecutionException;
import org.jspecify.annotations.NullMarked;

/// How long can Java keep a packet? The next wait frees both native buffers. Copy the sender and
/// body before returning to the loop. Only wake can run on another thread.
@NullMarked
final class NativeTls implements AutoCloseable {
  static final int MAX_PACKET = 68 * 1024 * 1024;

  private static final int OK = 0;
  private static final int IDLE = 1;
  private static final int INVALID = 2;
  private static final int BUSY = 3;
  private static final int EXPIRED = 4;
  private static final int CONFIG = 5;
  private static final int LISTEN = 6;

  enum Kind {
    REQUEST,
    REPLY,
    LOST,
    TIMEOUT,
    AUTH
  }

  static final class Event {
    final Kind kind;
    final long number;
    final String peer;
    final byte[] data;

    Event(Kind kind, long number, String peer, byte[] data) {
      this.kind = kind;
      this.number = number;
      this.peer = peer;
      this.data = data;
    }
  }

  // quorumkit_transport_event on the 64-bit SDK. Leave room after the enum for uint64_t.
  private static final MemoryLayout EVENT =
      MemoryLayout.structLayout(
          JAVA_INT, MemoryLayout.paddingLayout(4), JAVA_LONG, ADDRESS, ADDRESS, JAVA_LONG);
  private static final SymbolLookup SYMBOLS = load();
  private static final MethodHandle OPEN =
      bind("open", FunctionDescriptor.of(JAVA_INT, ADDRESS, ADDRESS, ADDRESS, JAVA_INT, ADDRESS));
  private static final MethodHandle SEND =
      bind("send", FunctionDescriptor.of(JAVA_INT, ADDRESS, ADDRESS, ADDRESS, JAVA_LONG, ADDRESS));
  private static final MethodHandle NEXT =
      bind("next", FunctionDescriptor.of(JAVA_INT, ADDRESS, JAVA_INT, ADDRESS));
  private static final MethodHandle REPLY =
      bind("reply", FunctionDescriptor.of(JAVA_INT, ADDRESS, JAVA_LONG, ADDRESS, JAVA_LONG));
  private static final MethodHandle EXPIRE =
      bind("expire", FunctionDescriptor.of(JAVA_INT, ADDRESS, JAVA_LONG));
  private static final MethodHandle CANCEL =
      bind("cancel", FunctionDescriptor.of(JAVA_INT, ADDRESS, JAVA_LONG));
  private static final MethodHandle WAKE = bind("wake", FunctionDescriptor.ofVoid(ADDRESS));
  private static final MethodHandle CLOSE = bind("close", FunctionDescriptor.ofVoid(ADDRESS));

  private static SymbolLookup load() {
    if (ADDRESS.byteSize() != Long.BYTES) {
      throw new IllegalStateException("Use a 64-bit SDK");
    }

    System.loadLibrary("quorumkit_transport");
    return SymbolLookup.loaderLookup();
  }

  private static MethodHandle bind(String name, FunctionDescriptor signature) {
    var symbol = SYMBOLS.find("quorumkit_transport_" + name).orElseThrow();
    return Linker.nativeLinker().downcallHandle(symbol, signature);
  }

  private final MemorySegment handle;

  NativeTls(String group, String local, String directory, int timeout) {
    try (var arena = Arena.ofConfined()) {
      var out = arena.allocate(ADDRESS);
      int result;
      try {
        result =
            (int)
                OPEN.invokeExact(
                    arena.allocateFrom(group),
                    arena.allocateFrom(local),
                    arena.allocateFrom(directory),
                    timeout,
                    out);
      } catch (Throwable failure) {
        throw new IllegalStateException(failure);
      }

      handle =
          switch (result) {
            case OK -> out.get(ADDRESS, 0);
            case CONFIG ->
                throw new IllegalStateException("Check the TLS roster, keys and provider");
            case LISTEN -> throw new IllegalStateException("Cannot bind the local TLS address");
            default -> throw new IllegalStateException("Cannot open the TLS transport");
          };
    }
  }

  long send(String peer, byte[] data) {
    try (var arena = Arena.ofConfined()) {
      var number = arena.allocate(JAVA_LONG);
      var bytes = arena.allocateFrom(JAVA_BYTE, data);
      int result;
      try {
        result =
            (int)
                SEND.invokeExact(handle, arena.allocateFrom(peer), bytes, bytes.byteSize(), number);
      } catch (Throwable failure) {
        throw new IllegalStateException(failure);
      }

      return switch (result) {
        case OK -> number.get(JAVA_LONG, 0);
        case INVALID -> throw new IllegalArgumentException("Check the TLS destination");
        case BUSY -> throw new RejectedExecutionException("TLS route busy");
        default -> throw new IllegalStateException("TLS send failed");
      };
    }
  }

  Optional<Event> next(int wait) {
    try (var arena = Arena.ofConfined()) {
      var out = arena.allocate(EVENT);
      int result;
      try {
        result = (int) NEXT.invokeExact(handle, wait, out);
      } catch (Throwable failure) {
        throw new IllegalStateException(failure);
      }

      if (result == IDLE) {
        return Optional.empty();
      }
      if (result != OK) {
        throw new IllegalStateException("TLS listener stopped");
      }

      var kind = Kind.values()[out.get(JAVA_INT, 0)];
      long number = out.get(JAVA_LONG, 8);
      String peer;
      try {
        peer = name(out.get(ADDRESS, 16));
      } catch (CharacterCodingException invalid) {
        // A roster can name a peer with bytes that have no Java spelling.
        cancel(number);
        return Optional.empty();
      }

      long size = out.get(JAVA_LONG, 32);
      if (size < 0 || size > MAX_PACKET) {
        throw new IllegalStateException("Invalid TLS packet length");
      }
      var bytes = out.get(ADDRESS, 24).reinterpret(size).toArray(JAVA_BYTE);
      return Optional.of(new Event(kind, number, peer, bytes));
    }
  }

  private static String name(MemorySegment pointer) throws CharacterCodingException {
    var bytes = pointer.reinterpret(257);
    for (int i = 0; i < bytes.byteSize(); i++) {
      if (bytes.get(JAVA_BYTE, i) == 0) {
        return UTF_8.newDecoder().decode(bytes.asSlice(0, i).asByteBuffer()).toString();
      }
    }
    throw new IllegalStateException("Invalid TLS peer name");
  }

  void reply(long number, byte[] data) {
    try (var arena = Arena.ofConfined()) {
      var bytes = arena.allocateFrom(JAVA_BYTE, data);
      int result;
      try {
        result = (int) REPLY.invokeExact(handle, number, bytes, bytes.byteSize());
      } catch (Throwable failure) {
        throw new IllegalStateException(failure);
      }

      if (result == BUSY) {
        cancel(number);
      } else if (result != OK && result != EXPIRED) {
        throw new IllegalStateException("TLS reply failed");
      }
    }
  }

  // Only an outstanding call can reach the owner deadline. C returns
  // its terminal event after the socket releases the packet.
  void expire(long number) {
    int result;
    try {
      result = (int) EXPIRE.invokeExact(handle, number);
    } catch (Throwable failure) {
      throw new IllegalStateException(failure);
    }
    if (result != OK) {
      throw new IllegalStateException("Unknown TLS call at expiry");
    }
  }

  void cancel(long number) {
    int result;
    try {
      result = (int) CANCEL.invokeExact(handle, number);
    } catch (Throwable failure) {
      throw new IllegalStateException(failure);
    }

    if (result != OK && result != EXPIRED) {
      throw new IllegalStateException("TLS cancellation failed");
    }
  }

  void wake() {
    try {
      WAKE.invokeExact(handle);
    } catch (Throwable failure) {
      throw new IllegalStateException(failure);
    }
  }

  @Override
  public void close() {
    try {
      CLOSE.invokeExact(handle);
    } catch (Throwable failure) {
      throw new IllegalStateException(failure);
    }
  }
}
