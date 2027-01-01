package org.quorumkit.raft;

import static java.lang.foreign.ValueLayout.ADDRESS;
import static java.lang.foreign.ValueLayout.JAVA_BOOLEAN;
import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;

import java.lang.foreign.Arena;
import java.lang.foreign.FunctionDescriptor;
import java.lang.foreign.Linker;
import java.lang.foreign.MemoryLayout;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.SymbolLookup;
import java.lang.invoke.MethodHandle;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.function.Consumer;
import org.jspecify.annotations.NullMarked;

/// Which Java action runs next? The native clock knows only tickets, times and routes. Read one
/// result before returning to Java so a callback can reuse the same output buffer.
@NullMarked
final class NativeTimeline implements AutoCloseable {
  record Event(long ticket, long time, boolean dropped) {}

  // Match quorumkit/raft/timeline.h. The last seven bytes pad the event to an eight-byte boundary.
  private static final MemoryLayout EVENT =
      MemoryLayout.structLayout(JAVA_LONG, JAVA_LONG, JAVA_BOOLEAN, MemoryLayout.paddingLayout(7));
  private static final int OK = 0;
  private static final int EMPTY = 1;
  private static final int INVALID = 2;
  private static final SymbolLookup SYMBOLS = load();
  private static final MethodHandle OPEN = bind("open", JAVA_LONG, ADDRESS);
  private static final MethodHandle CLOSE = downcall("close", FunctionDescriptor.ofVoid(ADDRESS));
  private static final MethodHandle JOIN = bind("join", ADDRESS, ADDRESS, JAVA_LONG, ADDRESS);
  private static final MethodHandle LEAVE = bind("leave", ADDRESS, JAVA_LONG);
  private static final MethodHandle ISOLATE = bind("isolate", ADDRESS, JAVA_LONG, ADDRESS);
  private static final MethodHandle ISOLATED =
      bind("isolated", ADDRESS, JAVA_LONG, ADDRESS, ADDRESS);
  private static final MethodHandle CUT = bind("cut", ADDRESS, JAVA_LONG, ADDRESS, ADDRESS);
  private static final MethodHandle HEAL = bind("heal", ADDRESS, JAVA_LONG);
  private static final MethodHandle SCHEDULE = bind("schedule", ADDRESS, JAVA_LONG, ADDRESS);
  private static final MethodHandle TRANSMIT =
      bind("transmit", ADDRESS, JAVA_LONG, ADDRESS, ADDRESS, JAVA_LONG, ADDRESS);
  private static final MethodHandle CANCEL = bind("cancel", ADDRESS, JAVA_LONG);
  private static final MethodHandle NEXT = bind("next", ADDRESS, JAVA_LONG, ADDRESS);
  private static final MethodHandle IN_FLIGHT = bind("in_flight", ADDRESS, JAVA_LONG, ADDRESS);

  private static SymbolLookup load() {
    System.loadLibrary("quorumkit_raft_simulation");
    return SymbolLookup.loaderLookup();
  }

  private static MethodHandle bind(String name, MemoryLayout... inputs) {
    return downcall(name, FunctionDescriptor.of(JAVA_INT, inputs));
  }

  private static MethodHandle downcall(String name, FunctionDescriptor signature) {
    var symbol = SYMBOLS.find("quorumkit_raft_timeline_" + name).orElseThrow();
    return Linker.nativeLinker().downcallHandle(symbol, signature);
  }

  private static void check(int status) {
    if (status == INVALID) {
      throw new IllegalArgumentException("Invalid Raft clock time, group or peer");
    }
    if (status != OK) {
      throw new IllegalStateException("Raft simulation clock stopped");
    }
  }

  // The last group closes the queue. A clock running only host timers has no group to close
  // it. Let the arena release that clock. Keep this action free of references to its arena.
  private static final class Release implements Consumer<MemorySegment> {
    private final AtomicBoolean closed = new AtomicBoolean();

    @Override
    public void accept(MemorySegment handle) {
      if (closed.compareAndSet(/* expectedValue= */ false, /* newValue= */ true)) {
        try {
          CLOSE.invokeExact(handle);
        } catch (Throwable failure) {
          throw new IllegalStateException(failure);
        }
      }
    }
  }

  private final Release release = new Release();
  private final MemorySegment output;
  private final MemorySegment handle;

  NativeTimeline(long now) {
    var arena = Arena.ofAuto();
    output = arena.allocate(EVENT);
    try {
      check((int) OPEN.invokeExact(now, output));
      handle = output.get(ADDRESS, 0).reinterpret(1, arena, release);
    } catch (Throwable failure) {
      throw new IllegalStateException(failure);
    }
  }

  @Override
  public void close() {
    release.accept(handle);
  }

  long join(String name, long seed) {
    int status;
    try (var arena = Arena.ofConfined()) {
      status = (int) JOIN.invokeExact(handle, arena.allocateFrom(name), seed, output);
    } catch (Throwable failure) {
      throw new IllegalStateException(failure);
    }

    if (status == INVALID) {
      throw new IllegalArgumentException("Group already open on this network: " + name);
    }
    check(status);
    return output.get(JAVA_LONG, 0);
  }

  void leave(long group) {
    change(LEAVE, group);
  }

  void heal(long group) {
    change(HEAL, group);
  }

  void cancel(long ticket) {
    change(CANCEL, ticket);
  }

  private void change(MethodHandle operation, long id) {
    int status;
    try {
      status = (int) operation.invokeExact(handle, id);
    } catch (Throwable failure) {
      throw new IllegalStateException(failure);
    }
    check(status);
  }

  void isolate(long group, String peer) {
    int status;
    try (var arena = Arena.ofConfined()) {
      status = (int) ISOLATE.invokeExact(handle, group, arena.allocateFrom(peer));
    } catch (Throwable failure) {
      throw new IllegalStateException(failure);
    }
    check(status);
  }

  boolean isolated(long group, String peer) {
    int status;
    try (var arena = Arena.ofConfined()) {
      status = (int) ISOLATED.invokeExact(handle, group, arena.allocateFrom(peer), output);
    } catch (Throwable failure) {
      throw new IllegalStateException(failure);
    }
    check(status);
    return output.get(JAVA_BOOLEAN, 0);
  }

  void cut(long group, String from, String to) {
    int status;
    try (var arena = Arena.ofConfined()) {
      status =
          (int) CUT.invokeExact(handle, group, arena.allocateFrom(from), arena.allocateFrom(to));
    } catch (Throwable failure) {
      throw new IllegalStateException(failure);
    }
    check(status);
  }

  long schedule(long at) {
    int status;
    try {
      status = (int) SCHEDULE.invokeExact(handle, at, output);
    } catch (Throwable failure) {
      throw new IllegalStateException(failure);
    }
    check(status);
    return output.get(JAVA_LONG, 0);
  }

  // Ticket zero means the link was already down. No callback will arrive for this send.
  long transmit(long group, String from, String to, long millis) {
    if (millis < 0) {
      throw new IllegalArgumentException("Negative transmission time");
    }
    int status;
    try (var arena = Arena.ofConfined()) {
      status =
          (int)
              TRANSMIT.invokeExact(
                  handle, group, arena.allocateFrom(from), arena.allocateFrom(to), millis, output);
    } catch (Throwable failure) {
      throw new IllegalStateException(failure);
    }
    if (status == EMPTY) {
      return 0;
    }

    check(status);
    return output.get(JAVA_LONG, 0);
  }

  long inFlight(long group) {
    int status;
    try {
      status = (int) IN_FLIGHT.invokeExact(handle, group, output);
    } catch (Throwable failure) {
      throw new IllegalStateException(failure);
    }

    check(status);
    return output.get(JAVA_LONG, 0);
  }

  Event next(long deadline) {
    int status;
    try {
      status = (int) NEXT.invokeExact(handle, deadline, output);
    } catch (Throwable failure) {
      throw new IllegalStateException(failure);
    }
    if (status == EMPTY) {
      return new Event(0, deadline, /* dropped= */ false);
    }

    check(status);
    return new Event(
        output.get(JAVA_LONG, 0), output.get(JAVA_LONG, 8), output.get(JAVA_BOOLEAN, 16));
  }
}
