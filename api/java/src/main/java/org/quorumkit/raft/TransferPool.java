package org.quorumkit.raft;

import java.time.Duration;
import java.util.Optional;
import java.util.concurrent.locks.ReentrantLock;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.internal.TransferSlots;

/// Can the south district send its book while the north district waits for the ferry? Share one
/// packet allowance across replicas. The first attachment selects the direction and clock. Give
/// incoming stages and outgoing packets separate pools. Use live replicas or one simulation
/// timeline per pool.
@NullMarked
public final class TransferPool implements AutoCloseable {
  private final int jobs;
  private final long memory;
  private final int copies;
  private final int turnMillis;
  private final ReentrantLock lease = new ReentrantLock();
  private Optional<Object> domain = Optional.empty();
  private volatile Optional<TransferSlots> slots = Optional.empty();
  private boolean closed;

  /// Allow one checked image and all copies of its packet per job. Count the native and Java
  /// frames, the outgoing array, the TLS queue, the downcall and the socket buffer. Leave room for
  /// ordinary traffic, the application and incoming offers separately.
  ///
  /// @param jobs concurrent packets from 1 through 4096
  /// @param memoryBytes total allowance, checked against the largest offer on first attachment
  /// @param packetCopies at least six, including bridge and transport copies
  /// @param turn time for a waiting voter to wake, in positive whole milliseconds
  public TransferPool(int jobs, long memoryBytes, int packetCopies, Duration turn) {
    long millis = Raft.millis(turn);
    if (jobs < 1
        || jobs > 4096
        || memoryBytes <= 0
        || packetCopies < 6
        || millis > Integer.MAX_VALUE
        || !Duration.ofMillis(millis).equals(turn)) {
      throw new IllegalArgumentException("Invalid transfer pool limits");
    }
    this.jobs = jobs;
    memory = memoryBytes;
    copies = packetCopies;
    turnMillis = (int) millis;
  }

  void attach(NativeDriver driver, EventLoop loop, boolean incoming) {
    if (!lease.tryLock()) {
      throw new RejectedException("Transfer pool busy");
    }
    try {
      Object clock = loop instanceof Timeline ? loop : this;
      if (closed || !domain.orElse(clock).equals(clock)) {
        throw new IllegalArgumentException("Use an open transfer pool on one clock");
      }
      if (slots.isEmpty()) {
        slots =
            Optional.of(
                new TransferSlots(jobs, memory, copies, turnMillis, loop instanceof Timeline));
        domain = Optional.of(clock);
      }
      driver.shareTransfers(slots.orElseThrow(), incoming);
    } finally {
      lease.unlock();
    }
  }

  /// A snapshot of the reservations. The peaks start at pool creation and can come from different
  /// transfers. Count charged payload bytes including all configured copies.
  ///
  /// @param jobs active reservations
  /// @param bytes total charge in bytes
  /// @param peakJobs most simultaneous jobs
  /// @param peakBytes largest total charge in bytes
  /// @param waiting voters with a place in line
  public record Usage(long jobs, long bytes, long peakJobs, long peakBytes, long waiting) {}

  /// Sample on any thread. A concurrent change can hide a sample. The first attachment opens the
  /// native pool. Closing this handle ends reporting.
  ///
  /// @return one complete reading when available
  public Optional<Usage> usage() {
    return slots
        .flatMap(TransferSlots::read)
        .map(view ->
            new Usage(
                view.jobs(), view.bytes(), view.peakJobs(), view.peakBytes(), view.waiting()));
  }

  /// Close attachment. Voters already using this pool keep their allowance through shutdown.
  @Override
  public void close() {
    lease.lock();
    try {
      closed = true;
      slots.ifPresent(TransferSlots::close);
    } finally {
      lease.unlock();
    }
  }
}
