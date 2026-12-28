package org.quorumkit.swim;

import static java.lang.foreign.ValueLayout.ADDRESS;
import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;

import java.lang.foreign.Arena;
import java.lang.foreign.FunctionDescriptor;
import java.lang.foreign.Linker;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.SymbolLookup;
import java.lang.invoke.MethodHandle;
import java.util.List;
import org.jspecify.annotations.NullMarked;

/// Can a bad ACK erase the last ping? The C API replaces the step only on success. Keep its
/// pointers in the detector's arena and copy the data before the host sees it.
@NullMarked
final class NativeSwim implements AutoCloseable {
  static final int MAX_PEERS = 512;
  static final int MAX_HELPERS = 16;
  static final int MAX_PACKET = 1143;

  private static final SymbolLookup SYMBOLS = load();

  private static SymbolLookup load() {
    if (ADDRESS.byteSize() != Long.BYTES) {
      throw new IllegalStateException("Use a 64-bit SDK");
    }

    System.loadLibrary("quorumkit_native");
    return SymbolLookup.loaderLookup();
  }

  // Resolve all six functions together after checking that this SDK includes SWIM.
  private static final class Calls {
    static final MethodHandle OPEN =
        bind(
            "open",
            FunctionDescriptor.of(
                JAVA_INT, ADDRESS, JAVA_LONG, ADDRESS, JAVA_LONG, ADDRESS, ADDRESS));
    static final MethodHandle CLOSE = bind("close", FunctionDescriptor.of(JAVA_INT, ADDRESS));

    private static final FunctionDescriptor SEND =
        FunctionDescriptor.of(JAVA_INT, ADDRESS, JAVA_LONG, JAVA_LONG, ADDRESS, JAVA_LONG, ADDRESS);
    static final MethodHandle PROBE = bind("probe", SEND);
    static final MethodHandle RECEIVE = bind("receive", SEND);

    private static final FunctionDescriptor UPDATE =
        FunctionDescriptor.of(JAVA_INT, ADDRESS, JAVA_LONG, ADDRESS, ADDRESS);
    static final MethodHandle TIMEOUT = bind("timeout", UPDATE);
    static final MethodHandle NOTICE = bind("notice", UPDATE);

    private static MethodHandle bind(String name, FunctionDescriptor signature) {
      var symbol = SYMBOLS.find("quorumkit_swim_" + name).orElseThrow();
      return Linker.nativeLinker().downcallHandle(symbol, signature);
    }
  }

  private final Arena arena;
  private final MemorySegment handle;
  private final MemorySegment step;
  private final MemorySegment input;

  NativeSwim(Swim settings, long node, long boot, long now, List<Report> others) {
    if (SYMBOLS.find("quorumkit_swim_open").isEmpty()) {
      throw new IllegalStateException("Build with -Pswim=true");
    }

    int count = others.size();
    if (count > MAX_PEERS) {
      throw new IllegalArgumentException("Choose up to 512 SWIM peers");
    }

    // The step lives across calls. close() takes over once the handle opens.
    @SuppressWarnings("MustBeClosedChecker")
    var storage = Arena.ofConfined();
    try (var temp = Arena.ofConfined()) {
      step = storage.allocate(NativeStep.LAYOUT);
      input = storage.allocate(MAX_PACKET, Long.BYTES);

      var options =
          temp.allocateFrom(
              JAVA_LONG,
              node,
              boot,
              settings.directWait(),
              settings.period(),
              settings.grace(),
              settings.copies(),
              settings.room());
      var rows = temp.allocate(NativeStep.REPORT, count);
      for (int i = 0; i < count; i++) {
        NativeStep.putReport(
            rows.asSlice(i * NativeStep.REPORT.byteSize(), NativeStep.REPORT), others.get(i));
      }

      var out = temp.allocate(ADDRESS);
      int status;
      try {
        status = (int) Calls.OPEN.invokeExact(options, now, rows, (long) count, out, step);
      } catch (Throwable failure) {
        throw new IllegalStateException(failure);
      }

      check(status);
      handle = out.get(ADDRESS, 0);
      arena = storage;
    } catch (RuntimeException | Error failure) {
      storage.close();
      throw failure;
    }
  }

  Step probe(long now, long subject, long[] helpers) {
    if (helpers.length > MAX_HELPERS) {
      throw new IllegalArgumentException("Choose up to 16 SWIM helpers");
    }

    input.copyFrom(MemorySegment.ofArray(helpers));
    return send(Calls.PROBE, now, subject, helpers.length);
  }

  Step receive(long now, long sender, byte[] bytes) {
    if (bytes.length == 0 || bytes.length > MAX_PACKET) {
      throw new IllegalArgumentException("Invalid SWIM packet length");
    }

    input.copyFrom(MemorySegment.ofArray(bytes));
    return send(Calls.RECEIVE, now, sender, bytes.length);
  }

  private Step send(MethodHandle call, long now, long node, long count) {
    int status;
    try {
      status = (int) call.invokeExact(handle, now, node, input, count, step);
    } catch (Throwable failure) {
      throw new IllegalStateException(failure);
    }

    check(status);
    return lastStep();
  }

  Step timeout(long now, Step.Timer timer) {
    NativeStep.putTimer(input, timer);
    return update(Calls.TIMEOUT, now);
  }

  Step notice(long now, Report report) {
    NativeStep.putReport(input, report);
    return update(Calls.NOTICE, now);
  }

  private Step update(MethodHandle call, long now) {
    int status;
    try {
      status = (int) call.invokeExact(handle, now, input, step);
    } catch (Throwable failure) {
      throw new IllegalStateException(failure);
    }

    check(status);
    return lastStep();
  }

  Step lastStep() {
    return NativeStep.copy(step);
  }

  private static void check(int status) {
    switch (status) {
      case 0 -> {}
      case 1 -> throw new IllegalArgumentException("Invalid SWIM input");
      case 2 -> throw new ArithmeticException("SWIM clock or counter exhausted");
      default -> throw new IllegalStateException("SWIM detector unavailable");
    }
  }

  @Override
  public void close() {
    int status;
    try {
      status = (int) Calls.CLOSE.invokeExact(handle);
    } catch (Throwable failure) {
      throw new IllegalStateException(failure);
    }

    check(status);
    arena.close();
  }
}
