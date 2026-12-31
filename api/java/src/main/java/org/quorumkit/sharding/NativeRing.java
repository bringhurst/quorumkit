package org.quorumkit.sharding;

import static java.lang.foreign.ValueLayout.ADDRESS;
import static java.lang.foreign.ValueLayout.JAVA_BOOLEAN;
import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;

import java.lang.foreign.Arena;
import java.lang.foreign.FunctionDescriptor;
import java.lang.foreign.Linker;
import java.lang.foreign.MemoryLayout;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.SegmentAllocator;
import java.lang.foreign.SymbolLookup;
import java.lang.invoke.MethodHandle;
import java.math.BigInteger;
import java.util.ArrayList;
import java.util.List;
import java.util.Optional;
import org.jspecify.annotations.NullMarked;

/// How does a width of `2^64` fit in the C result? The extra bit travels in the `full` field. These
/// layouts match `quorumkit/sharding.h` on the 64-bit SDK.
@NullMarked
final class NativeRing {
  private static final BigInteger SIZE = BigInteger.ONE.shiftLeft(64);
  private static final MemoryLayout RANGE = MemoryLayout.structLayout(JAVA_LONG, JAVA_LONG);
  private static final MemoryLayout ROW = MemoryLayout.structLayout(RANGE, JAVA_LONG, JAVA_LONG);
  private static final MemoryLayout ROUTE =
      MemoryLayout.structLayout(JAVA_LONG, JAVA_LONG, JAVA_LONG);

  // C pads the count to the alignment of its first field.
  private static final MemoryLayout COUNT =
      MemoryLayout.structLayout(JAVA_LONG, JAVA_BOOLEAN, MemoryLayout.paddingLayout(7));

  private static final SymbolLookup SYMBOLS = load();
  private static final MethodHandle CONTAINS =
      bind("range_contains", JAVA_BOOLEAN, RANGE, JAVA_LONG);
  private static final MethodHandle OVERLAPS = bind("range_overlaps", JAVA_BOOLEAN, RANGE, RANGE);
  private static final MethodHandle WITHIN = bind("range_within", JAVA_BOOLEAN, RANGE, RANGE);
  private static final MethodHandle WIDTH = bind("range_width", COUNT, RANGE);
  private static final MethodHandle SPLIT =
      bind("range_split", JAVA_BOOLEAN, RANGE, JAVA_LONG, ADDRESS);
  private static final MethodHandle JOIN = bind("range_join", JAVA_BOOLEAN, RANGE, RANGE, ADDRESS);
  private static final MethodHandle PARTITION =
      bind("range_partition", JAVA_INT, COUNT, JAVA_LONG, ADDRESS);

  private static final MethodHandle ALLOWS =
      bind("row_allows", JAVA_BOOLEAN, ROW, JAVA_LONG, JAVA_BOOLEAN, JAVA_LONG, ROUTE);
  private static final MethodHandle REASSIGN =
      bind("ring_reassign", JAVA_INT, ADDRESS, ROW, JAVA_LONG, JAVA_LONG, ADDRESS);
  private static final MethodHandle SPLIT_ROW =
      bind("ring_split", JAVA_INT, ADDRESS, ROW, ROW, ROW, ADDRESS);
  private static final MethodHandle MERGE_ROWS =
      bind("ring_merge", JAVA_INT, ADDRESS, ROW, ROW, ROW, ADDRESS);
  private static final MethodHandle CREATE =
      bind("ring_create", JAVA_INT, ADDRESS, JAVA_LONG, JAVA_BOOLEAN, ADDRESS);
  private static final MethodHandle DESTROY =
      downcall("ring_destroy", FunctionDescriptor.ofVoid(ADDRESS));
  private static final MethodHandle LOOKUP = bind("ring_lookup", ADDRESS, ADDRESS, JAVA_LONG);
  private static final MethodHandle QUERY =
      bind("ring_overlaps", JAVA_LONG, ADDRESS, RANGE, ADDRESS, JAVA_LONG);

  private NativeRing() {}

  private static SymbolLookup load() {
    if (ADDRESS.byteSize() != Long.BYTES) {
      throw new IllegalStateException("Use a 64-bit SDK");
    }

    System.loadLibrary("quorumkit_native");
    return SymbolLookup.loaderLookup();
  }

  private static MethodHandle bind(String name, MemoryLayout result, MemoryLayout... inputs) {
    return downcall(name, FunctionDescriptor.of(result, inputs));
  }

  private static MethodHandle downcall(String name, FunctionDescriptor signature) {
    var symbol = SYMBOLS.find("quorumkit_" + name).orElseThrow();
    return Linker.nativeLinker().downcallHandle(symbol, signature);
  }

  private static MemorySegment put(Arena arena, Range range) {
    return arena.allocateFrom(JAVA_LONG, range.start(), range.stop());
  }

  private static Range readRange(MemorySegment data) {
    return new Range(data.get(JAVA_LONG, 0), data.get(JAVA_LONG, 8));
  }

  private static Row readRow(MemorySegment data) {
    return new Row(readRange(data), data.get(JAVA_LONG, 16), data.get(JAVA_LONG, 24));
  }

  static boolean contains(Range range, long key) {
    try (var arena = Arena.ofConfined()) {
      return (boolean) CONTAINS.invokeExact(put(arena, range), key);
    } catch (Throwable failure) {
      throw new IllegalStateException(failure);
    }
  }

  static boolean overlaps(Range first, Range second) {
    return compare(OVERLAPS, first, second);
  }

  static boolean within(Range range, Range outer) {
    return compare(WITHIN, range, outer);
  }

  private static boolean compare(MethodHandle call, Range first, Range second) {
    try (var arena = Arena.ofConfined()) {
      return (boolean) call.invokeExact(put(arena, first), put(arena, second));
    } catch (Throwable failure) {
      throw new IllegalStateException(failure);
    }
  }

  static BigInteger width(Range range) {
    try (var arena = Arena.ofConfined()) {
      // A downcall returning a struct takes the result allocator as its first argument.
      var count = (MemorySegment) WIDTH.invokeExact((SegmentAllocator) arena, put(arena, range));
      if (count.get(JAVA_BOOLEAN, 8)) {
        return SIZE;
      }

      long low = count.get(JAVA_LONG, 0);
      var value = BigInteger.valueOf(low);
      return low < 0 ? value.add(SIZE) : value;
    } catch (Throwable failure) {
      throw new IllegalStateException(failure);
    }
  }

  static List<Range> split(Range range, long cut) {
    try (var arena = Arena.ofConfined()) {
      var children = arena.allocate(RANGE, 2);
      boolean ok;
      try {
        ok = (boolean) SPLIT.invokeExact(put(arena, range), cut, children);
      } catch (Throwable failure) {
        throw new IllegalStateException(failure);
      }

      if (!ok) {
        throw new IllegalArgumentException("Choose a cut inside the range after its start");
      }

      return List.of(readRange(children), readRange(children.asSlice(RANGE.byteSize())));
    }
  }

  static Range join(Range first, Range next) {
    try (var arena = Arena.ofConfined()) {
      var joined = arena.allocate(RANGE);
      boolean ok;
      try {
        ok = (boolean) JOIN.invokeExact(put(arena, first), put(arena, next), joined);
      } catch (Throwable failure) {
        throw new IllegalStateException(failure);
      }

      if (!ok) {
        throw new IllegalArgumentException("Expected consecutive disjoint ranges");
      }

      return readRange(joined);
    }
  }

  static Range partition(BigInteger count, long index) {
    if (count.signum() <= 0 || count.compareTo(SIZE) > 0) {
      throw new IllegalArgumentException("Choose one through 2^64 rows");
    }

    try (var arena = Arena.ofConfined()) {
      // Only 2^64 has a zero low word. The C rule compares the index as unsigned.
      var size = arena.allocate(COUNT);
      size.set(JAVA_LONG, 0, count.longValue());
      size.set(JAVA_BOOLEAN, 8, count.equals(SIZE));
      var result = arena.allocate(RANGE);

      int status;
      try {
        status = (int) PARTITION.invokeExact(size, index, result);
      } catch (Throwable failure) {
        throw new IllegalStateException(failure);
      }

      return switch (status) {
        case 0 -> readRange(result);
        case 1 -> throw new IllegalArgumentException("Partition index out of range");
        default -> throw new IllegalStateException("Could not start the Lean runtime");
      };
    }
  }

  private static void writeRow(MemorySegment data, Row row) {
    data.set(JAVA_LONG, 0, row.range().start());
    data.set(JAVA_LONG, 8, row.range().stop());
    data.set(JAVA_LONG, 16, row.group());
    data.set(JAVA_LONG, 24, row.generation());
  }

  static boolean allows(Row current, long term, boolean retired, long key, Route request) {
    try (var arena = Arena.ofConfined()) {
      var row = arena.allocate(ROW);
      writeRow(row, current);
      var route =
          arena.allocateFrom(JAVA_LONG, request.group(), request.generation(), request.term());

      try {
        return (boolean) ALLOWS.invokeExact(row, term, retired, key, route);
      } catch (Throwable failure) {
        throw new IllegalStateException(failure);
      }
    }
  }

  static MemorySegment reassign(MemorySegment handle, Row expected, long group, long generation) {
    try (var arena = Arena.ofConfined()) {
      var row = arena.allocate(ROW);
      writeRow(row, expected);
      var out = arena.allocate(ADDRESS);

      int status;
      try {
        status = (int) REASSIGN.invokeExact(handle, row, group, generation, out);
      } catch (Throwable failure) {
        throw new IllegalStateException(failure);
      }

      return index(status, out, "Stale assignment or epoch");
    }
  }

  static MemorySegment splitRow(MemorySegment handle, Row expected, Row left, Row right) {
    return edit(SPLIT_ROW, handle, expected, left, right);
  }

  static MemorySegment mergeRows(MemorySegment handle, Row left, Row right, Row parent) {
    return edit(MERGE_ROWS, handle, left, right, parent);
  }

  // Both calls pass three rows by value. The result owns a new copy of the edited map.
  private static MemorySegment edit(
      MethodHandle change, MemorySegment handle, Row first, Row second, Row third) {
    try (var arena = Arena.ofConfined()) {
      var a = arena.allocate(ROW);
      var b = arena.allocate(ROW);
      var c = arena.allocate(ROW);
      writeRow(a, first);
      writeRow(b, second);
      writeRow(c, third);

      var out = arena.allocate(ADDRESS);
      int status;
      try {
        status = (int) change.invokeExact(handle, a, b, c, out);
      } catch (Throwable failure) {
        throw new IllegalStateException(failure);
      }

      return index(status, out, "Stale assignment or invalid halves");
    }
  }

  static MemorySegment create(List<Row> rows, boolean complete) {
    try (var arena = Arena.ofConfined()) {
      var data = arena.allocate(ROW, rows.size());
      for (int i = 0; i < rows.size(); i++) {
        writeRow(data.asSlice(i * ROW.byteSize(), ROW), rows.get(i));
      }

      // The index copies the rows. Only its handle outlives the arena.
      var out = arena.allocate(ADDRESS);
      int status;
      try {
        status = (int) CREATE.invokeExact(data, (long) rows.size(), complete, out);
      } catch (Throwable failure) {
        throw new IllegalStateException(failure);
      }

      return index(status, out, "Overlapping rows or a gap in a complete map");
    }
  }

  private static MemorySegment index(int status, MemorySegment out, String reason) {
    return switch (status) {
      case 0 -> out.get(ADDRESS, 0);
      case 1 -> throw new IllegalArgumentException(reason);
      case 2 -> throw new OutOfMemoryError("Could not allocate the ring");
      default -> throw new IllegalStateException("Could not build the ring");
    };
  }

  static Optional<Row> lookup(MemorySegment handle, long key) {
    MemorySegment hit;
    try {
      hit = (MemorySegment) LOOKUP.invokeExact(handle, key);
    } catch (Throwable failure) {
      throw new IllegalStateException(failure);
    }

    if (hit.equals(MemorySegment.NULL)) {
      return Optional.empty();
    }

    return Optional.of(readRow(hit.reinterpret(ROW.byteSize())));
  }

  private static long copyHits(
      MemorySegment handle, MemorySegment query, MemorySegment hits, long capacity) {
    try {
      return (long) QUERY.invokeExact(handle, query, hits, capacity);
    } catch (Throwable failure) {
      throw new IllegalStateException(failure);
    }
  }

  static List<Row> query(MemorySegment handle, Range range) {
    try (var arena = Arena.ofConfined()) {
      // No writer can change the count between these two calls.
      var query = put(arena, range);
      long count = copyHits(handle, query, MemorySegment.NULL, 0);
      if (count == 0) {
        return List.of();
      }

      var hits = arena.allocate(ROW, count);
      if (copyHits(handle, query, hits, count) != count) {
        throw new IllegalStateException("Ring changed during lookup");
      }

      var result = new ArrayList<Row>(Math.toIntExact(count));
      for (int i = 0; i < count; i++) {
        result.add(readRow(hits.asSlice(i * ROW.byteSize(), ROW)));
      }

      return List.copyOf(result);
    }
  }

  static void destroy(MemorySegment handle) {
    try {
      DESTROY.invokeExact(handle);
    } catch (Throwable failure) {
      throw new IllegalStateException(failure);
    }
  }
}
