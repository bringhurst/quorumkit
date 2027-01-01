package org.quorumkit.raft;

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
  /// Elapsed milliseconds on this loop's clock. Use the same clock for every deadline.
  long now();

  /// Queue an action for the owner to run after the current event.
  void post(Runnable action);

  /// Schedule an action at an absolute time on this clock. Run the returned action to cancel it.
  Runnable schedule(long at, Runnable action);

  // A failing application can start shutdown between the caller's
  // decision to close and this post. The caller still joins the owner.
  default void postStop(Runnable action) {
    post(action);
  }

  void shutdown();

  /// Check before queuing work. A close that joins its own thread would wait forever.
  void checkBlocking();

  default void awaitStop(CompletableFuture<Boolean> stopped) {
    stopped.join();
  }

  default <T> T start(Supplier<T> action) {
    var result = new CompletableFuture<T>();
    post(() -> {
      try {
        result.complete(action.get());
      } catch (Throwable failure) {
        result.completeExceptionally(failure);
      }
    });

    return result.join();
  }

  /// Wait with whatever time remains after queueing. A simulation runs the intervening events on
  /// the caller's thread to make progress toward the same deadline.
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

    private void execute(Runnable action) {
      executor.execute(() -> {
        owner = Thread.currentThread();
        action.run();
      });
    }

    @Override
    public void post(Runnable action) {
      try {
        execute(action);
      } catch (RejectedExecutionException closed) {
        throw new IllegalStateException("Replica closed", closed);
      }
    }

    @Override
    public void postStop(Runnable action) {
      try {
        execute(action);
      } catch (RejectedExecutionException closed) {
        // The owner can shut down the executor before close posts its
        // request. Engine.close still waits for that owner to finish.
        if (!executor.isShutdown()) {
          throw closed;
        }
      }
    }

    @Override
    public Runnable schedule(long at, Runnable action) {
      var timer = executor.schedule(action, at - now(), TimeUnit.MILLISECONDS);
      return () -> timer.cancel(false);
    }

    @Override
    public void checkBlocking() {
      if (Thread.currentThread() == owner) {
        throw new IllegalStateException("A transition cannot wait on its own replica");
      }
    }

    @Override
    public void shutdown() {
      executor.shutdown();
    }
  }
}
