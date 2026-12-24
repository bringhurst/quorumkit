package org.quorumkit.coordination;

import java.time.Duration;
import java.util.concurrent.TimeUnit;
import java.util.function.LongSupplier;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.raft.RequestTimeoutException;

/// Spend one timeout across the calls needed to observe a change or claim a ticket.
@NullMarked
record Deadline(LongSupplier clock, long until) {
  static long systemMillis() {
    return TimeUnit.NANOSECONDS.toMillis(System.nanoTime());
  }

  static Deadline after(LongSupplier clock, Duration timeout) {
    return new Deadline(clock, Math.addExact(clock.getAsLong(), timeout.toMillis()));
  }

  Duration remaining() {
    long left = until - clock.getAsLong();
    if (left <= 0) {
      throw new RequestTimeoutException();
    }

    return Duration.ofMillis(left);
  }
}
