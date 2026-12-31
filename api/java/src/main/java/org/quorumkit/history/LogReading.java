package org.quorumkit.history;

import static java.lang.foreign.ValueLayout.ADDRESS;
import static java.lang.foreign.ValueLayout.JAVA_BYTE;
import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;

import java.lang.foreign.Arena;
import java.lang.foreign.FunctionDescriptor;
import java.lang.foreign.Linker;
import java.lang.foreign.MemoryLayout;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.SymbolLookup;
import java.lang.invoke.MethodHandle;
import java.util.List;
import org.jspecify.annotations.NullMarked;

/// One reading of a committed log. Offsets count records from zero in this log. Each record can
/// contain any bytes. An empty record still takes one offset. IDs and offsets are unsigned.
@NullMarked
public final class LogReading {
  private final long log;
  private final long reader;
  private final long base;
  private final List<byte[]> prior;
  private final List<byte[]> records;

  /// Copy a reading that starts at zero.
  ///
  /// @param log identity of the log across restarts
  /// @param reader label for this reader in the recording
  /// @param records committed records in order
  public LogReading(long log, long reader, List<byte[]> records) {
    this(log, reader, records, 0, List.of());
  }

  /// Copy a reading after compaction. Leave `prior` empty when the prefix is missing.
  ///
  /// @param log identity of the log across restarts
  /// @param reader label for this reader in the recording
  /// @param records committed records from `base` onward
  /// @param base offset of the first record after the cut
  /// @param prior this reader's trusted prefix covering `[0, base)`
  public LogReading(long log, long reader, List<byte[]> records, long base, List<byte[]> prior) {
    this.log = log;
    this.reader = reader;
    this.base = base;
    this.prior = prior.stream().map(byte[]::clone).toList();
    this.records = records.stream().map(byte[]::clone).toList();
  }

  /// What the two observations establish. Checking freshness requires a separate read barrier.
  public sealed interface Verdict permits Agreement, Conflict, MissingPrefix {}

  /// Both readers saw the same bytes at every offset they both covered.
  ///
  /// @param length number of matching records from zero
  public record Agreement(long length) implements Verdict {}

  /// A reading needs its own trusted prefix before comparison.
  ///
  /// @param reader label for the reading with a gap
  /// @param length number of records needed from zero
  public record MissingPrefix(long reader, long length) implements Verdict {}

  /// First position at which the two readers saw different records.
  ///
  /// @param offset zero-based record offset
  /// @param left evidence from the first reader
  /// @param right evidence from the second reader
  public record Conflict(long offset, Evidence left, Evidence right) implements Verdict {}

  /// The reader and the bytes it saw at a conflicting position.
  public static final class Evidence {
    private final long reader;
    private final byte[] bytes;

    private Evidence(long reader, byte[] bytes) {
      this.reader = reader;
      this.bytes = bytes.clone();
    }

    /// {@return the reader's ID}
    public long reader() {
      return reader;
    }

    /// {@return a copy of this reader's record}
    public byte[] bytes() {
      return bytes.clone();
    }
  }

  private Evidence at(long offset) {
    // A mismatch can lie before the cut on one side and after it on the other.
    var record =
        offset < base
            ? prior.get(Math.toIntExact(offset))
            : records.get(Math.toIntExact(offset - base));
    return new Evidence(reader, record);
  }

  /// Compare the two committed readings. The bytes stay available after the native call returns.
  ///
  /// @param other second reading of this log
  /// @return the common length, the first mismatch or the missing prefix
  /// @throws IllegalArgumentException if the logs differ
  public Verdict checkAgainst(LogReading other) {
    try (var arena = Arena.ofConfined()) {
      var offset = arena.allocate(JAVA_LONG);
      int status = Native.check(Native.put(arena, this), Native.put(arena, other), offset);
      long value = offset.get(JAVA_LONG, 0);

      return switch (status) {
        case 0 -> new Agreement(value);
        case 1 -> new Conflict(value, at(value), other.at(value));
        case 2 -> new MissingPrefix(reader, value);
        case 3 -> new MissingPrefix(other.reader, value);
        case 4 -> throw new IllegalArgumentException("Expected two readings of the same log");
        default -> throw new IllegalStateException("Could not start the Lean runtime");
      };
    }
  }

  // Each record and each array of records is a pointer and a count in the 64-bit C ABI.
  private static final class Native {
    private static final MemoryLayout SPAN = MemoryLayout.structLayout(ADDRESS, JAVA_LONG);
    private static final MemoryLayout READING =
        MemoryLayout.structLayout(JAVA_LONG, JAVA_LONG, JAVA_LONG, SPAN, SPAN);
    private static final MethodHandle CHECK = load();

    private static MethodHandle load() {
      if (ADDRESS.byteSize() != Long.BYTES) {
        throw new IllegalStateException("Use a 64-bit SDK");
      }

      System.loadLibrary("quorumkit_native");
      var symbol = SymbolLookup.loaderLookup().find("quorumkit_check_log").orElseThrow();
      return Linker.nativeLinker()
          .downcallHandle(symbol, FunctionDescriptor.of(JAVA_INT, ADDRESS, ADDRESS, ADDRESS));
    }

    private static void span(MemorySegment target, long start, MemorySegment data, long count) {
      target.set(ADDRESS, start, data);
      target.set(JAVA_LONG, start + ADDRESS.byteSize(), count);
    }

    private static void putRecords(
        Arena arena, MemorySegment target, long start, List<byte[]> values) {
      var rows = arena.allocate(SPAN, values.size());
      for (int i = 0; i < values.size(); i++) {
        var bytes = values.get(i);
        span(rows, i * SPAN.byteSize(), arena.allocateFrom(JAVA_BYTE, bytes), bytes.length);
      }

      span(target, start, rows, values.size());
    }

    private static MemorySegment put(Arena arena, LogReading reading) {
      var data = arena.allocate(READING);
      data.set(JAVA_LONG, 0, reading.log);
      data.set(JAVA_LONG, 8, reading.reader);
      data.set(JAVA_LONG, 16, reading.base);

      putRecords(arena, data, 24, reading.prior);
      putRecords(arena, data, 24 + SPAN.byteSize(), reading.records);
      return data;
    }

    private static int check(MemorySegment left, MemorySegment right, MemorySegment offset) {
      try {
        return (int) CHECK.invokeExact(left, right, offset);
      } catch (Throwable failure) {
        throw new IllegalStateException(failure);
      }
    }
  }
}
