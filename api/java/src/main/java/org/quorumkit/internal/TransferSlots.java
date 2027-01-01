package org.quorumkit.internal;

import static java.lang.foreign.ValueLayout.ADDRESS;
import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;

import java.lang.foreign.Arena;
import java.lang.foreign.FunctionDescriptor;
import java.lang.foreign.MemorySegment;
import java.lang.invoke.MethodHandle;
import java.util.Optional;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.locks.ReentrantReadWriteLock;
import org.jspecify.annotations.NullMarked;

/// Which native reservation belongs to this outgoing packet? Keep the opaque hold independent of
/// the voter. Its transport can finish on another thread after a timeout or shutdown.
@NullMarked
public final class TransferSlots implements AutoCloseable {
  private static final MethodHandle OPEN =
      NativeHandle.bind(
          "raft_transfer_pool",
          FunctionDescriptor.of(ADDRESS, JAVA_INT, JAVA_LONG, JAVA_INT, JAVA_INT, JAVA_INT));
  private static final MethodHandle CLOSE =
      NativeHandle.bind("raft_transfer_close", FunctionDescriptor.ofVoid(ADDRESS));
  private static final MethodHandle READ =
      NativeHandle.bind("raft_transfer_usage", FunctionDescriptor.of(JAVA_INT, ADDRESS, ADDRESS));
  private static final MethodHandle SHARE =
      NativeHandle.bind(
          "raft_attach_transfer_pool", FunctionDescriptor.of(JAVA_INT, ADDRESS, ADDRESS, JAVA_INT));
  private static final MethodHandle HOLD =
      NativeHandle.bind("raft_transfer_hold", FunctionDescriptor.of(ADDRESS, ADDRESS, JAVA_LONG));
  private static final MethodHandle RELEASE =
      NativeHandle.bind("raft_transfer_release", FunctionDescriptor.ofVoid(ADDRESS));

  // Only close needs exclusive access. The reporter never takes a
  // voter lock or competes with a voter for a reservation.
  private final ReentrantReadWriteLock lease = new ReentrantReadWriteLock();
  private final MemorySegment pool;
  private boolean closed;

  /// Open one native allowance. The host serializes attachment and close.
  ///
  /// @param jobs simultaneous transfers
  /// @param bytes total data bytes
  /// @param copies packet copies per offer
  /// @param turnMillis time for a waiting voter to wake
  /// @param sharedTicks use the shared simulation clock
  public TransferSlots(int jobs, long bytes, int copies, int turnMillis, boolean sharedTicks) {
    try {
      pool = (MemorySegment) OPEN.invokeExact(jobs, bytes, copies, turnMillis, sharedTicks ? 1 : 0);
    } catch (Throwable failure) {
      throw new IllegalStateException(failure);
    }
    if (pool.equals(MemorySegment.NULL)) {
      throw new IllegalArgumentException("Cannot open snapshot transfer pool");
    }
  }

  /// A copy of the five counters in native order.
  ///
  /// @param jobs active reservations
  /// @param bytes charged payload bytes
  /// @param peakJobs most simultaneous jobs
  /// @param peakBytes maximum charge in bytes
  /// @param waiting voters with a place in line
  public record Reading(long jobs, long bytes, long peakJobs, long peakBytes, long waiting) {}

  /// {@return one reading if the handle is open and no change interrupts the sample}
  public Optional<Reading> read() {
    if (!lease.readLock().tryLock()) {
      return Optional.empty();
    }
    try (var arena = Arena.ofConfined()) {
      if (closed) {
        return Optional.empty();
      }
      var fields = arena.allocate(JAVA_LONG, 5);
      int status;
      try {
        status = (int) READ.invokeExact(pool, fields);
      } catch (Throwable failure) {
        throw new IllegalStateException(failure);
      }
      if (status == 1) {
        return Optional.empty();
      }
      if (status != 0) {
        throw new IllegalStateException("Cannot read snapshot transfer pool");
      }
      return Optional.of(
          new Reading(
              fields.getAtIndex(JAVA_LONG, 0),
              fields.getAtIndex(JAVA_LONG, 1),
              fields.getAtIndex(JAVA_LONG, 2),
              fields.getAtIndex(JAVA_LONG, 3),
              fields.getAtIndex(JAVA_LONG, 4)));
    } finally {
      lease.readLock().unlock();
    }
  }

  void attach(MemorySegment voter, boolean incoming) {
    if (!lease.readLock().tryLock()) {
      throw new IllegalArgumentException("Transfer pool closing");
    }
    int status;
    try {
      if (closed) {
        throw new IllegalArgumentException("Transfer pool closed");
      }
      try {
        status = (int) SHARE.invokeExact(voter, pool, incoming ? 1 : 0);
      } catch (Throwable failure) {
        throw new IllegalStateException(failure);
      }
    } finally {
      lease.readLock().unlock();
    }
    if (status == 2) {
      throw new IllegalArgumentException("Attach once and use separate sender and receiver pools");
    }
    if (status != 0) {
      throw new IllegalStateException("Cannot attach the Raft voter");
    }
  }

  static Runnable hold(MemorySegment voter, long id) {
    // Allocate the release action before taking the native reference.
    return new Hold(voter, id);
  }

  private static final class Hold implements Runnable {
    private final AtomicBoolean released = new AtomicBoolean();
    private final MemorySegment credit;

    Hold(MemorySegment voter, long id) {
      try {
        credit = (MemorySegment) HOLD.invokeExact(voter, id);
      } catch (Throwable failure) {
        throw new IllegalStateException(failure);
      }
      if (credit.equals(MemorySegment.NULL)) {
        throw new IllegalStateException("Missing snapshot transfer credit");
      }
    }

    @Override
    public void run() {
      // A transport can complete inline and then throw. Only the first
      // completion owns the native reference.
      if (released.compareAndSet(/* expectedValue= */ false, /* newValue= */ true)) {
        try {
          RELEASE.invokeExact(credit);
        } catch (Throwable failure) {
          throw new IllegalStateException(failure);
        }
      }
    }
  }

  @Override
  public void close() {
    lease.writeLock().lock();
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
      lease.writeLock().unlock();
    }
  }
}
