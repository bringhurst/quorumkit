package org.quorumkit.raft;

import java.util.PriorityQueue;
import java.util.concurrent.CompletableFuture;
import java.util.function.BooleanSupplier;
import org.jspecify.annotations.NullMarked;

/// Which comes first when a heartbeat and an election timer both arrive at millisecond 500? Run the
/// one scheduled first. Recording that order lets the same workload replay a tie.
@NullMarked
final class Timeline implements EventLoop {
  private record Event(long at, long sequence, Runnable action) implements Comparable<Event> {
    @Override
    public int compareTo(Event other) {
      int byTime = Long.compare(at, other.at);
      return byTime == 0 ? Long.compare(sequence, other.sequence) : byTime;
    }
  }

  private final Thread owner = Thread.currentThread();
  private final PriorityQueue<Event> queue = new PriorityQueue<>();
  private long now;
  private long sequence;
  private boolean dispatching;

  private void checkOwner() {
    if (Thread.currentThread() != owner) {
      throw new IllegalStateException("Run a simulation on its opening thread");
    }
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
    var event = new Event(Math.max(now(), at), sequence++, action);
    queue.add(event);
    return () -> queue.remove(event);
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
      var next = queue.peek();
      if (next == null || next.at() > deadline) {
        now = deadline;
        return;
      }

      queue.remove();
      now = next.at();
      dispatching = true;
      try {
        next.action().run();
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
    queue.clear();
  }
}
