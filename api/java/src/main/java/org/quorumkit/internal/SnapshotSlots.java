package org.quorumkit.internal;

import static java.lang.foreign.ValueLayout.ADDRESS;
import static java.lang.foreign.ValueLayout.JAVA_BYTE;
import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;

import java.lang.foreign.Arena;
import java.lang.foreign.FunctionDescriptor;
import java.lang.foreign.MemorySegment;
import java.lang.invoke.MethodHandle;
import java.util.concurrent.locks.ReentrantLock;
import org.jspecify.annotations.NullMarked;

/// Who owns the shared slot while Java encodes the book? Borrow the pool for admission only. The
/// native voter keeps the permit through publication or cancellation.
@NullMarked
public final class SnapshotSlots implements AutoCloseable {
  private static final MethodHandle OPEN =
      NativeHandle.bind(
          "raft_pool",
          FunctionDescriptor.of(
              ADDRESS, JAVA_INT, JAVA_LONG, JAVA_LONG, JAVA_LONG, JAVA_LONG, JAVA_LONG));
  private static final MethodHandle CLOSE =
      NativeHandle.bind("raft_pool_close", FunctionDescriptor.ofVoid(ADDRESS));
  private static final MethodHandle RESERVE =
      NativeHandle.bind(
          "raft_reserve_capture",
          FunctionDescriptor.of(
              JAVA_INT, ADDRESS, ADDRESS, JAVA_LONG, ADDRESS, JAVA_LONG, ADDRESS));
  private static final MethodHandle RELEASE =
      NativeHandle.bind("raft_release_capture", FunctionDescriptor.ofVoid(ADDRESS));

  private final ReentrantLock lease = new ReentrantLock();
  private final MemorySegment pool;
  private boolean closed;

  /// Open one pool for voters on the same volume.
  ///
  /// @param jobs simultaneous jobs
  /// @param memory combined host and native bytes
  /// @param staging private file bytes
  /// @param reserve bytes to leave free
  /// @param rate bytes per second, zero for no pacing
  /// @param burst rate credit in bytes
  public SnapshotSlots(int jobs, long memory, long staging, long reserve, long rate, long burst) {
    try {
      pool = (MemorySegment) OPEN.invokeExact(jobs, memory, staging, reserve, rate, burst);
    } catch (Throwable failure) {
      throw new IllegalStateException(failure);
    }
    if (pool.equals(MemorySegment.NULL)) {
      throw new IllegalArgumentException("Cannot open the Raft snapshot pool");
    }
  }

  /// A copy of the admission. The ticket stays on the voter thread.
  ///
  /// @param outcome local reservation result
  /// @param trigger scheduling rule for a new job
  /// @param index inclusive cut or current base
  /// @param retryMillis next scheduling alarm, zero when absent
  public record Offer(int outcome, int trigger, long index, long retryMillis) {}

  Offer reserve(MemorySegment voter, long now, byte[] request) {
    // A competing voter always gets a deferral. A concurrent close must
    // wait only for this borrow, never for a codec or storage call.
    if (!lease.tryLock()) {
      return new Offer(6, 0, 0, 0);
    }
    try (var arena = Arena.ofConfined()) {
      if (closed) {
        throw new IllegalArgumentException("Snapshot pool closed");
      }
      var input = arena.allocateFrom(JAVA_BYTE, request);
      var output = arena.allocate(JAVA_LONG, 4);
      int status;
      try {
        status = (int) RESERVE.invokeExact(voter, pool, now, input, input.byteSize(), output);
      } catch (Throwable failure) {
        throw new IllegalStateException(failure);
      }
      return switch (status) {
        case 0 ->
            new Offer(
                Math.toIntExact(output.getAtIndex(JAVA_LONG, 0)),
                Math.toIntExact(output.getAtIndex(JAVA_LONG, 1)),
                output.getAtIndex(JAVA_LONG, 2),
                output.getAtIndex(JAVA_LONG, 3));
        case 2 -> throw new IllegalArgumentException("Invalid snapshot request, clock or limits");
        case 9 -> new Offer(6, 0, 0, 0);
        default -> throw new IllegalStateException("Cannot check the Raft log");
      };
    } finally {
      lease.unlock();
    }
  }

  static void release(MemorySegment voter) {
    try {
      RELEASE.invokeExact(voter);
    } catch (Throwable failure) {
      throw new IllegalStateException(failure);
    }
  }

  /// Close admission. Outstanding jobs own their credit independently.
  @Override
  public void close() {
    lease.lock();
    try {
      if (!closed) {
        closed = true;
        try {
          CLOSE.invokeExact(pool);
        } catch (Throwable failure) {
          throw new IllegalStateException(failure);
        }
      }
    } finally {
      lease.unlock();
    }
  }
}
