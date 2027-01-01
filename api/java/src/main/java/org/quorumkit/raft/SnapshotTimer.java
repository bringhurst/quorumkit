package org.quorumkit.raft;

import java.time.Duration;
import java.util.Optional;
import java.util.OptionalLong;
import java.util.function.BooleanSupplier;
import java.util.function.Supplier;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.raft.SnapshotSchedule.State;

/// Bob's last fee can reach its age limit on a quiet link. Keep one local alarm on the voter clock.
/// The native owner rechecks the current prefix before every capture.
@NullMarked
final class SnapshotTimer {
  private static final Duration BUSY_DELAY = Duration.ofMillis(250);

  private final EventLoop loop;
  private final BooleanSupplier closing;
  private volatile SnapshotSchedule view =
      new SnapshotSchedule(State.OFF, Optional.empty(), OptionalLong.empty());
  private Runnable cancel = () -> {};
  private Optional<Job> current = Optional.empty();

  SnapshotTimer(EventLoop loop, BooleanSupplier closing) {
    this.loop = loop;
    this.closing = closing;
  }

  SnapshotSchedule view() {
    return view;
  }

  void start(long expires, Supplier<SnapshotPool.Result> check) {
    disable();
    var job = new Job(expires, check);
    current = Optional.of(job);
    job.arm(loop.now());
  }

  void disable() {
    clear();
    view = new SnapshotSchedule(State.OFF, Optional.empty(), OptionalLong.empty());
  }

  void stop() {
    clear();
    view = new SnapshotSchedule(State.STOPPED, view.last(), OptionalLong.empty());
  }

  private void clear() {
    current = Optional.empty();
    cancel.run();
    cancel = () -> {};
  }

  // A new entry can spend the log allowance before commit. A reply
  // can finish replay without moving the leader's applied index.
  void replayProgress() {
    if (view.last().orElse(null) instanceof SnapshotPool.Skipped skip
        && skip.reason() == SnapshotPool.Reason.REPLAY) {
      changed();
    }
  }

  // Queue after application and reply processing. A check can itself
  // publish a cut. Do not recurse or rearm for that same publication.
  void changed() {
    if (current.isPresent() && (view.state() == State.IDLE || view.state() == State.ARMED)) {
      var job = current.orElseThrow();
      if (job.waitingForCredit) {
        return;
      }
      // Keep the first due ticket. Replacing it on every application
      // could push the writer behind a steady stream of new fees.
      long now = loop.now();
      if (view.nextMillis().isEmpty() || now < view.nextMillis().orElseThrow()) {
        job.arm(now);
      }
    }
  }

  private final class Job {
    private final long expires;
    private final Supplier<SnapshotPool.Result> check;
    private boolean waitingForCredit;

    Job(long expires, Supplier<SnapshotPool.Result> check) {
      this.expires = expires;
      this.check = check;
    }

    void arm(long at) {
      cancel.run();
      view = new SnapshotSchedule(State.ARMED, view.last(), OptionalLong.of(at));
      cancel = loop.schedule(at, this::visit);
    }

    private void visit() {
      // A canceled ticket from an older registration cannot use a newer
      // capacity sample, even when both alarms have the same due tick.
      if (current.orElse(null) != this || closing.getAsBoolean()) {
        return;
      }
      cancel = () -> {};
      waitingForCredit = false;
      long now = loop.now();
      if (now >= expires) {
        pause(State.NEED_SPACE);
        return;
      }

      view = new SnapshotSchedule(State.CHECKING, view.last(), OptionalLong.empty());
      try {
        var result = check.get();
        view = new SnapshotSchedule(State.IDLE, Optional.of(result), OptionalLong.empty());
        switch (result) {
          case SnapshotPool.Saved ignored -> {}
          case SnapshotPool.Retry ignored -> pause(State.NEED_SPACE);
          case SnapshotPool.Skipped skipped -> next(now, skipped);
        }
      } catch (RuntimeException | Error failure) {
        // A known private codec failure leaves the old cut and voter
        // available. A storage failure may already have stopped the owner.
        if (current.isPresent()) {
          pause(State.PAUSED);
        }
        if (failure instanceof Error fatal) {
          throw fatal;
        }
      }
    }

    private void pause(State state) {
      clear();
      view = new SnapshotSchedule(state, view.last(), OptionalLong.empty());
    }

    private void next(long now, SnapshotPool.Skipped skipped) {
      switch (skipped.reason()) {
        case UNCHANGED -> {}
        case WAIT, MISSING_BYTES, REPLAY ->
            skipped.retryAfter().ifPresent(delay -> arm(Math.addExact(now, delay.toMillis())));
        case CONTENDED, FULL, RUNNING, MEMORY, STAGING, PACED, BACKOFF -> {
          // Another applied fee cannot refill the rate bucket or release
          // a worker. Keep these retries off the per-entry path.
          waitingForCredit = true;
          long delay = skipped.retryAfter().orElse(BUSY_DELAY).toMillis();
          arm(Math.addExact(now, delay));
        }
        case RESERVE, UNKNOWN_SPACE -> pause(State.NEED_SPACE);
        case BEHIND, EXPIRED, CLOCK_LIMIT -> pause(State.PAUSED);
      }
    }
  }
}
