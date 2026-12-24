package org.quorumkit;

import java.util.concurrent.CompletableFuture;
import java.util.concurrent.ExecutionException;
import java.util.concurrent.RejectedExecutionException;
import java.util.concurrent.ScheduledThreadPoolExecutor;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.TimeoutException;
import java.util.function.Supplier;
import org.checkerframework.checker.nullness.qual.Nullable;
import org.jspecify.annotations.NullMarked;

/// The live loop queues work on one platform thread. Simulation drives the same work in time order.
@NullMarked
interface EventLoop {
  long now();

  void post(Runnable action);

  Runnable schedule(long at, Runnable action);

  void shutdown();

  default void awaitStop(CompletableFuture<Boolean> stopped) {
    stopped.join();
  }

  default <T> T start(Supplier<T> action) {
    var result = new CompletableFuture<T>();
    post(
        () -> {
          try {
            result.complete(action.get());
          } catch (Throwable failure) {
            result.completeExceptionally(failure);
          }
        });

    return result.join();
  }

  default <T> T await(CompletableFuture<T> result, long deadline) throws InterruptedException {
    try {
      return result.get(Math.max(0, deadline - now()), TimeUnit.MILLISECONDS);
    } catch (TimeoutException timeout) {
      throw new RequestTimeoutException(timeout);
    } catch (ExecutionException failure) {
      if (failure.getCause() instanceof RuntimeException cause) {
        throw cause;
      }

      throw new IllegalStateException(failure.getCause());
    }
  }

  final class Live implements EventLoop {
    private final long origin = System.nanoTime();
    private final ScheduledThreadPoolExecutor executor;
    private volatile @Nullable Thread owner;

    Live(String peer) {
      executor =
          new ScheduledThreadPoolExecutor(
              1, Thread.ofPlatform().name("quorumkit-" + peer).factory());
      executor.setRemoveOnCancelPolicy(true);
      executor.setExecuteExistingDelayedTasksAfterShutdownPolicy(false);
    }

    @Override
    public long now() {
      return TimeUnit.NANOSECONDS.toMillis(System.nanoTime() - origin);
    }

    @Override
    public void post(Runnable action) {
      try {
        executor.execute(
            () -> {
              owner = Thread.currentThread();
              action.run();
            });
      } catch (RejectedExecutionException closed) {
        throw new IllegalStateException("Replica closed", closed);
      }
    }

    @Override
    public Runnable schedule(long at, Runnable action) {
      var timer = executor.schedule(action, at - now(), TimeUnit.MILLISECONDS);
      return () -> timer.cancel(false);
    }

    @Override
    public <T> T await(CompletableFuture<T> result, long deadline) throws InterruptedException {
      if (Thread.currentThread() == owner) {
        throw new IllegalStateException("A transition cannot wait on its own replica");
      }

      return EventLoop.super.await(result, deadline);
    }

    @Override
    public void shutdown() {
      executor.shutdown();
    }
  }
}
