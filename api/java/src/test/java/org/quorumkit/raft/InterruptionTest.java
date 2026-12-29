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

/// Alice requests a certified copy. Interrupt her during encoding and the fund keeps all $100. Try
/// again as the replica applies the charge. The fund should have $99 left.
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

    var fund = StateMachine.returningNewState(100L, slow, Long::sum);
    interrupt(fund, pause, InterruptedException.class, 100L);
  }

  @Test
  void collectTheReceiptAfterApplication() throws Exception {
    var pause = new Pause();
    var fund =
        StateMachine.returningNewState(
            100L,
            Codec.int64(),
            (balance, amount) -> {
              pause.stopHere();
              return balance + amount;
            });

    interrupt(fund, pause, InterruptedWriteException.class, 99L);
  }

  private static void interrupt(
      StateMachine<Long, Long, Long> fund,
      Pause pause,
      Class<? extends InterruptedException> expected,
      long balance)
      throws Exception {
    var caller = new CompletableFuture<Thread>();
    try (var desk = Raft.inMemory("fees").open(fund);
        var callers = Executors.newVirtualThreadPerTaskExecutor()) {
      var payment =
          callers.submit(() -> {
            caller.complete(Thread.currentThread());
            assertThrowsExactly(expected, () -> desk.submit(-1L));
            return Thread.currentThread().isInterrupted();
          });

      try {
        assertTrue(pause.arrived.await(3, TimeUnit.SECONDS));
        caller.get().interrupt();
        assertTrue(payment.get());
      } finally {
        pause.resume.countDown();
      }
      assertEquals(balance, desk.readWithQuorum());
    }
  }

  @Test
  void anInterruptedCallerNeverQueuesAPayment() throws Exception {
    var fund = StateMachine.returningNewState(100L, Codec.int64(), Long::sum);
    try (var desk = Raft.inMemory("fees").open(fund);
        var callers = Executors.newVirtualThreadPerTaskExecutor()) {
      var payment =
          callers.submit(() -> {
            Thread.currentThread().interrupt();
            assertThrowsExactly(InterruptedException.class, () -> desk.submit(-1L));
            return Thread.currentThread().isInterrupted();
          });
      assertTrue(payment.get());
      assertEquals(100L, desk.readWithQuorum());
    }
  }
}
