package org.quorumkit.raft;

import java.time.Duration;
import java.util.Optional;
import java.util.OptionalLong;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicReference;
import org.jspecify.annotations.NullMarked;
import org.jspecify.annotations.Nullable;
import org.quorumkit.internal.SnapshotSlots;

/// Can the printer and the fee book stage their next images on one volume? Share this pool across
/// the voters that use the volume. Each voter reserves before calling its encoder. An outstanding
/// job keeps its credit after the pool closes. Account for other processes separately.
@NullMarked
public final class SnapshotPool implements AutoCloseable {
  /// Rate for a staging pool or one replica's outgoing snapshots. Each has its own credit.
  /// Cancellation gives no refund.
  ///
  /// @param bytesPerSecond refill rate
  /// @param burstBytes maximum credit, enough for a whole stage or the largest legal packet
  public record Rate(long bytesPerSecond, long burstBytes) {
    /// Check the rate and the native counter in thousandths of a byte.
    public Rate {
      if (bytesPerSecond <= 0 || burstBytes <= 0 || burstBytes > Long.divideUnsigned(-1L, 1000)) {
        throw new IllegalArgumentException("Invalid snapshot rate or burst");
      }
    }
  }

  /// Let a follower finish replaying the suffix before a routine local cut.
  ///
  /// @param maxDelay positive time from the first deferral on this base, in whole milliseconds
  /// @param maxLogBytes stop waiting at this many encoded bytes above the base, including entries
  ///   waiting to apply
  public record Grace(Duration maxDelay, long maxLogBytes) {
    /// Check both limits before scheduling work.
    public Grace {
      try {
        if (maxLogBytes <= 0
            || maxDelay.toMillis() < 1
            || !Duration.ofMillis(maxDelay.toMillis()).equals(maxDelay)) {
          throw new IllegalArgumentException("Use positive log bytes and whole milliseconds");
        }
      } catch (ArithmeticException overflow) {
        throw new IllegalArgumentException("Replay delay does not fit in milliseconds", overflow);
      }
    }
  }

  /// One check on the voter thread. Enforce the encoder ceiling in the codec. Include live state,
  /// encoded input, private decode and scratch space in hostBytes. The bridge charges its copies,
  /// native image records and file framing separately.
  ///
  /// @param policy local thresholds
  /// @param check event prompting the check
  /// @param maxStateBytes largest encoded state in bytes
  /// @param hostBytes application and codec memory in bytes
  /// @param growthBytes expected growth of other files during the capture
  /// @param blockBytes allocation unit for the stage
  /// @param minimum inclusive minimum index in this group, zero to request a new cut
  /// @param freeBytes volume allowance before this pool's reservations, empty if unknown
  /// @param grace optional replay allowance for entry and byte triggers
  public record Request(
      SnapshotPolicy policy,
      SnapshotPolicy.Check check,
      int maxStateBytes,
      long hostBytes,
      long growthBytes,
      long blockBytes,
      long minimum,
      OptionalLong freeBytes,
      Optional<Grace> grace) {
    /// Reject invalid sizes before asking the owner to run the codec.
    public Request {
      if (maxStateBytes < 0
          || maxStateBytes > NativeDriver.MAX_SNAPSHOT_BYTES
          || hostBytes < maxStateBytes
          || growthBytes < 0
          || blockBytes <= 0
          || minimum < 0
          || minimum == Long.MAX_VALUE
          || freeBytes.orElse(0) < 0) {
        throw new IllegalArgumentException("Invalid snapshot size, reserve or minimum index");
      }
    }
  }

  /// The result of a local capture request.
  public sealed interface Result permits Saved, Skipped, Retry {}

  /// The private stage ran out of space. Recheck the volume before trying again.
  ///
  /// @param base published position before the failed save
  /// @param retryAfter time from the publication attempt to the next check, empty on clock overflow
  public record Retry(Optional<CommitPosition> base, Optional<Duration> retryAfter)
      implements Result {}

  /// The publication and prefix edit both finished.
  ///
  /// @param cut inclusive position in the group
  /// @param trigger check that selected the cut
  public record Saved(CommitPosition cut, SnapshotPlan.Action trigger) implements Result {}

  /// The owner left the encoder idle.
  ///
  /// @param reason which check stopped the job
  /// @param base current published position on UNCHANGED, empty before the first save
  /// @param retryAfter time from the check to the next alarm
  public record Skipped(Reason reason, Optional<CommitPosition> base, Optional<Duration> retryAfter)
      implements Result {}

  /// Reasons in the order used by quorumkit/raft/capture.h starting at UNCHANGED.
  public enum Reason {
    /// The current image covers the request or there is no new applied work.
    UNCHANGED,
    /// No threshold reached.
    WAIT,
    /// The store has no encoded byte count.
    MISSING_BYTES,
    /// The job deadline passed.
    EXPIRED,
    /// Another voter was checking the pool.
    CONTENDED,
    /// The voter already has a job.
    RUNNING,
    /// All slots are busy.
    FULL,
    /// Other jobs still own the required memory.
    MEMORY,
    /// Other jobs still own the required staging space.
    STAGING,
    /// No volume reading.
    UNKNOWN_SPACE,
    /// The stage could leave too little space for required writes.
    RESERVE,
    /// The rate bucket needs time to refill.
    PACED,
    /// The next alarm would exceed the clock range.
    CLOCK_LIMIT,
    /// The voter has yet to apply through the minimum.
    BEHIND,
    /// The previous private stage ran out of space. Wait for the retry alarm.
    BACKOFF,
    /// Check again on a follower reply, log growth or the replay deadline.
    REPLAY
  }

  private final SnapshotSlots slots;
  private final long origin = System.nanoTime();
  private final AtomicReference<@Nullable Object> domain = new AtomicReference<>();

  /// Open the shared pool. Use it with live replicas or with one simulation timeline.
  ///
  /// @param jobs number of simultaneous jobs from 1 through 4096
  /// @param memoryBytes combined native and host memory allowance
  /// @param stagingBytes private file allowance
  /// @param reserveBytes bytes to leave for required log writes and recovery
  /// @param pace optional staging rate
  public SnapshotPool(
      int jobs, long memoryBytes, long stagingBytes, long reserveBytes, Optional<Rate> pace) {
    if (jobs < 1 || jobs > 4096 || memoryBytes <= 0 || stagingBytes <= 0 || reserveBytes < 0) {
      throw new IllegalArgumentException("Invalid snapshot pool limits");
    }
    slots =
        new SnapshotSlots(
            jobs,
            memoryBytes,
            stagingBytes,
            reserveBytes,
            pace.map(Rate::bytesPerSecond).orElse(0L),
            pace.map(Rate::burstBytes).orElse(0L));
  }

  // Each live voter starts counting at its own open. Only the pool's clock
  // can charge the same rate bucket across a restart. Simulations share a Timeline.
  long tick(EventLoop loop, long now) {
    Object key = loop instanceof Timeline ? loop : this;
    var previous = domain.compareAndExchange(null, key);
    if (previous != null && !previous.equals(key)) {
      throw new IllegalArgumentException("Use one clock per snapshot pool");
    }
    return loop instanceof Timeline
        ? now
        : TimeUnit.NANOSECONDS.toMillis(System.nanoTime() - origin);
  }

  SnapshotSlots.Offer reserve(
      NativeDriver driver, Request request, long now, long tick, long deadline) {
    return driver.reserveCapture(slots, request, now, tick, deadline);
  }

  static Skipped skip(
      SnapshotSlots.Offer offer, Optional<CommitPosition> base, long now, long tick) {
    var reasons = Reason.values();
    int code = offer.outcome() - 2;
    if (code < 0 || code >= reasons.length) {
      throw new IllegalStateException("Unknown Raft snapshot deferral");
    }
    var reason = reasons[code];
    long from = reason == Reason.PACED ? tick : now;
    if (offer.retryMillis() < 0) {
      return new Skipped(Reason.CLOCK_LIMIT, Optional.empty(), Optional.empty());
    }
    Optional<Duration> retry =
        offer.retryMillis() == 0
            ? Optional.empty()
            : Optional.of(Duration.ofMillis(offer.retryMillis() - from));
    return new Skipped(reason, reason == Reason.UNCHANGED ? base : Optional.empty(), retry);
  }

  /// Close admission without waiting for outstanding encoders.
  @Override
  public void close() {
    slots.close();
  }
}
