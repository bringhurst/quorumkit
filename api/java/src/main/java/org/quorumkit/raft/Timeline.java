package org.quorumkit.raft;

import java.util.HashMap;
import java.util.Map;
import java.util.Optional;
import java.util.concurrent.CompletableFuture;
import java.util.function.BooleanSupplier;
import java.util.function.Consumer;
import org.jspecify.annotations.NullMarked;

/// Which comes first when a heartbeat and an election timer both arrive at millisecond 500? The
/// native clock chooses the earlier ticket. Java keeps each action alive until its ticket returns.
@NullMarked
final class Timeline implements EventLoop {
  private final Thread owner = Thread.currentThread();
  private final Map<Long, Consumer<Boolean>> actions = new HashMap<>();
  private Optional<NativeTimeline> current = Optional.empty();
  private long now;
  private boolean dispatching;

  private void checkOwner() {
    if (Thread.currentThread() != owner) {
      throw new IllegalStateException("Run a simulation on its opening thread");
    }
  }

  // Closing the last group clears the queue. Reusing this network starts at the same instant.
  NativeTimeline host() {
    checkOwner();
    if (current.isEmpty()) {
      current = Optional.of(new NativeTimeline(now));
    }

    return current.orElseThrow();
  }

  @Override
  public long now() {
    checkOwner();
    return now;
  }

  @Override
  public void post(Runnable action) {
    schedule(now(), action);
  }

  @Override
  public Runnable schedule(long at, Runnable action) {
    var clock = host();
    long ticket = clock.schedule(Math.max(now, at));
    actions.put(ticket, dropped -> action.run());

    return () -> {
      checkOwner();
      // A replacement clock can issue ticket one again. An old cancellation cannot touch it.
      if (current.orElse(null) == clock && actions.remove(ticket) != null) {
        clock.cancel(ticket);
      }
    };
  }

  void send(long group, String from, String to, long millis, Consumer<Boolean> delivery) {
    long ticket = host().transmit(group, from, to, millis);
    if (ticket == 0) {
      delivery.accept(true);
    } else {
      actions.put(ticket, delivery);
    }
  }

  @Override
  public void checkBlocking() {
    checkOwner();
    if (dispatching) {
      throw new IllegalStateException("A simulation event cannot run the clock recursively");
    }
  }

  void runUntil(long deadline, BooleanSupplier done) {
    checkBlocking();
    while (!done.getAsBoolean()) {
      var event = host().next(deadline);
      now = event.time();
      if (event.ticket() == 0) {
        return;
      }

      // Forget the ticket before running the callback. A timer can replace itself here.
      var action = actions.remove(event.ticket());
      if (action == null) {
        throw new IllegalStateException("No action for ticket " + event.ticket());
      }

      dispatching = true;
      try {
        action.accept(event.dropped());
      } finally {
        dispatching = false;
      }
    }
  }

  @Override
  public <T> T await(CompletableFuture<T> result, long deadline) throws InterruptedException {
    if (Thread.interrupted()) {
      throw new InterruptedException();
    }

    runUntil(deadline, result::isDone);
    return EventLoop.super.await(result, deadline);
  }

  @Override
  public void awaitStop(CompletableFuture<Boolean> stopped) {
    runUntil(now(), stopped::isDone);
    stopped.join();
  }

  @Override
  public void shutdown() {
    checkBlocking();
    actions.clear();
    current.ifPresent(NativeTimeline::close);
    current = Optional.empty();
  }
}
