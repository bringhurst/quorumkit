package org.quorumkit;

import java.util.PriorityQueue;
import java.util.concurrent.CompletableFuture;
import java.util.function.BooleanSupplier;
import org.jspecify.annotations.NullMarked;

/// The sequence breaks ties between deliveries at the same virtual millisecond.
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

  @Override
  public long now() {
    if (Thread.currentThread() != owner) {
      throw new IllegalStateException("Run a simulation on its opening thread");
    }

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

  void runUntil(long deadline, BooleanSupplier done) {
    while (!done.getAsBoolean()) {
      var next = queue.peek();
      if (next == null || next.at() > deadline) {
        now = deadline;
        return;
      }

      queue.remove();
      now = next.at();
      next.action().run();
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
