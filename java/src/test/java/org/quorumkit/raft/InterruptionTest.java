package org.quorumkit.raft;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertThrowsExactly;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.util.concurrent.CompletableFuture;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.Executors;
import java.util.concurrent.TimeUnit;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.Timeout;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;

/// Stop Ada's call at two points. An encoder still has time to throw the order away. By the time
/// the till sees it, the club owes a dollar.
@NullMarked
@Timeout(15)
class InterruptionTest {
  private static final class Pause {
    final CountDownLatch arrived = new CountDownLatch(1);
    final CountDownLatch resume = new CountDownLatch(1);

    void stopHere() {
      arrived.countDown();
      try {
        assertTrue(resume.await(5, TimeUnit.SECONDS));
      } catch (InterruptedException interrupted) {
        Thread.currentThread().interrupt();
        throw new AssertionError(interrupted);
      }
    }
  }

  @Test
  void withdrawDuringEncoding() throws Exception {
    var pause = new Pause();
    var amounts = Codec.int64();
    var slow =
        Codec.<Long>of(
            value -> {
              pause.stopHere();
              return amounts.encode(value);
            },
            amounts::decode);

    var till = StateMachine.returningNewState(100L, slow, Long::sum);
    interrupt(till, pause, InterruptedException.class, 100L);
  }

  @Test
  void collectTheReceiptAfterApplication() throws Exception {
    var pause = new Pause();
    var till =
        StateMachine.returningNewState(
            100L,
            Codec.int64(),
            (balance, amount) -> {
              pause.stopHere();
              return balance + amount;
            });

    interrupt(till, pause, InterruptedWriteException.class, 99L);
  }

  private static void interrupt(
      StateMachine<Long, Long, Long> till,
      Pause pause,
      Class<? extends InterruptedException> expected,
      long balance)
      throws Exception {
    var caller = new CompletableFuture<Thread>();
    try (var shop = Raft.inMemory("orders").open(till);
        var callers = Executors.newVirtualThreadPerTaskExecutor()) {
      var sale =
          callers.submit(() -> {
            caller.complete(Thread.currentThread());
            assertThrowsExactly(expected, () -> shop.submit(-1L));
            return Thread.currentThread().isInterrupted();
          });

      try {
        assertTrue(pause.arrived.await(3, TimeUnit.SECONDS));
        caller.get().interrupt();
        assertTrue(sale.get());
      } finally {
        pause.resume.countDown();
      }
      assertEquals(balance, shop.readWithQuorum());
    }
  }

  @Test
  void anInterruptedCallerNeverQueuesAnOrder() throws Exception {
    var till = StateMachine.returningNewState(100L, Codec.int64(), Long::sum);
    try (var shop = Raft.inMemory("orders").open(till);
        var callers = Executors.newVirtualThreadPerTaskExecutor()) {
      var sale =
          callers.submit(() -> {
            Thread.currentThread().interrupt();
            assertThrowsExactly(InterruptedException.class, () -> shop.submit(-1L));
            return Thread.currentThread().isInterrupted();
          });
      assertTrue(sale.get());
      assertEquals(100L, shop.readWithQuorum());
    }
  }
}
