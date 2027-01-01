package org.quorumkit.raft;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertInstanceOf;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertThrowsExactly;
import static org.junit.jupiter.api.Assertions.assertTrue;
import static org.quorumkit.raft.ReplicaTest.SUMS;
import static org.quorumkit.raft.ReplicaTest.WAIT;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.time.Duration;
import java.util.Optional;
import java.util.OptionalLong;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.Executors;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicInteger;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.Timeout;
import org.junit.jupiter.api.io.TempDir;
import org.quorumkit.machine.Codec;
import org.quorumkit.raft.SnapshotPlan.Action;
import org.quorumkit.raft.SnapshotPolicy.Check;
import org.quorumkit.raft.SnapshotPool.Reason;
import org.quorumkit.raft.SnapshotPool.Request;
import org.quorumkit.raft.SnapshotPool.Saved;
import org.quorumkit.raft.SnapshotPool.Skipped;

/// Hold the fee book's encoder. Can the printer still take a payment and who owns the last slot?
@NullMarked
@Timeout(20)
class SnapshotPoolTest {
  private static final int MIB = 1 << 20;
  private static final SnapshotPolicy TWO =
      new SnapshotPolicy(OptionalLong.of(2), OptionalLong.empty(), Optional.empty(), 1);
  private static final Request REQUEST =
      new Request(
          TWO, Check.ROUTINE, 8, 256, 4096, 4096, 0, OptionalLong.of(MIB), Optional.empty());

  private static SnapshotPool slots() {
    return new SnapshotPool(1, MIB, MIB, 4096, Optional.empty());
  }

  @Test
  void admitBeforeEncoding(@TempDir Path path) throws InterruptedException {
    var calls = new AtomicInteger();
    var codec =
        Codec.<Long>of(
            value -> {
              calls.incrementAndGet();
              return Codec.int64().encode(value);
            },
            Codec.int64()::decode);
    var machine = SUMS.snapshotsWith("sum/1", codec);
    var local = Raft.group("fees").localPeer("a").directory(path);
    CommitPosition first;
    CommitPosition later;
    try (var pool = slots();
        var a = local.bootstrap("a").open(machine)) {
      var leader = a.awaitLeadership(WAIT);
      assertEquals(
          Reason.WAIT,
          assertInstanceOf(Skipped.class, a.saveSnapshot(pool, REQUEST, WAIT)).reason());
      first = leader.submitWithPosition(7L).position();
      var unknown =
          new Request(
              TWO, Check.ROUTINE, 8, 256, 4096, 4096, 0, OptionalLong.empty(), Optional.empty());
      assertEquals(
          Reason.UNKNOWN_SPACE,
          assertInstanceOf(Skipped.class, a.saveSnapshot(pool, unknown, WAIT)).reason());
      var behind =
          new Request(
              TWO,
              Check.MANUAL,
              8,
              256,
              4096,
              4096,
              first.index() + 1,
              OptionalLong.of(MIB),
              Optional.empty());
      assertEquals(
          Reason.BEHIND,
          assertInstanceOf(Skipped.class, a.saveSnapshot(pool, behind, WAIT)).reason());
      assertEquals(0, calls.get());

      assertEquals(new Saved(first, Action.ENTRIES), a.saveSnapshot(pool, REQUEST, WAIT));
      var covered = new Skipped(Reason.UNCHANGED, Optional.of(first), Optional.empty());
      assertEquals(covered, a.saveSnapshot(pool, REQUEST, WAIT));
      later = leader.submitWithPosition(2L).position();
      var old =
          new Request(
              TWO,
              Check.MANUAL,
              8,
              256,
              4096,
              4096,
              first.index(),
              OptionalLong.of(MIB),
              Optional.empty());
      assertEquals(covered, a.saveSnapshot(pool, old, WAIT));
      assertEquals(1, calls.get());
      assertEquals(1, a.takeSnapshotSaves().records().size());
    }
    try (var back = local.open(machine)) {
      assertEquals(7L, back.readLocal());
      assertEquals(first, back.lastUpdate().orElseThrow());
      assertEquals(9L, back.readAtLeast(later, WAIT));
    }
  }

  @Test
  void carryTwoRequestsThroughOneSave() throws InterruptedException {
    try (var pool = slots();
        var group = Simulation.group("fees").voters("a").open(SUMS)) {
      var a = group.awaitLeader();
      var first = a.submitWithPosition(7L).position();
      assertThrows(IllegalArgumentException.class, () -> a.requestSnapshot(-1));
      assertEquals(SnapshotInterest.Place.BEHIND, a.requestSnapshot(first.index() + 1).place());
      var bob = a.requestSnapshot(0).pending().orElseThrow();
      assertEquals(first.index(), bob.target());
      var later = a.submitWithPosition(2L).position();
      var carol = a.requestSnapshot(later.index()).pending().orElseThrow();

      var waiting = a.checkSnapshot(bob);
      assertEquals(SnapshotInterest.Place.READY, waiting.place());
      assertEquals(first.index(), waiting.pending().orElseThrow().target());
      assertEquals(later.index(), waiting.wanted().orElseThrow());
      assertTrue(a.latestSnapshotSave().isEmpty());
      var request =
          new Request(
              TWO,
              Check.MANUAL,
              8,
              256,
              4096,
              4096,
              waiting.wanted().orElseThrow(),
              OptionalLong.of(MIB),
              Optional.empty());
      assertEquals(new Saved(later, Action.MANUAL), a.saveSnapshot(pool, request, WAIT));
      for (var pending : new SnapshotInterest.Wait[] {bob, carol}) {
        var done = a.checkSnapshot(pending);
        assertEquals(SnapshotInterest.Place.COVERED, done.place());
        assertEquals(later, done.base().orElseThrow());
        assertTrue(done.wanted().isEmpty() && done.pending().isEmpty());
      }
      assertEquals(1, a.takeSnapshotSaves().records().size());

      // The simulator keeps the same disk handle. The owner has changed.
      group.crash(a);
      var back = group.restart("a");
      assertThrows(IllegalArgumentException.class, () -> back.checkSnapshot(bob));
      assertEquals(later, back.requestSnapshot(first.index()).base().orElseThrow());
    }
  }

  @Test
  void rejectInvalidReplayLimits() {
    for (var delay :
        new Duration[] {Duration.ZERO, Duration.ofNanos(1), Duration.ofSeconds(Long.MAX_VALUE)}) {
      assertThrows(IllegalArgumentException.class, () -> new SnapshotPool.Grace(delay, 4096));
    }
    assertThrows(IllegalArgumentException.class, () -> new SnapshotPool.Grace(WAIT, 0));
  }

  @Test
  void chargeEveryBridgeCopy() throws InterruptedException {
    // Both largest voter lists, both name fields, the position, length,
    // eight bytes of state and the checksum. The file count is on disk.
    long image = 5 + 2 * 260 + 16 + 2 * (4 + 512 * 260) + 4 + 8 + 4;
    long required = 2 * image + REQUEST.hostBytes() + 3 * REQUEST.maxStateBytes();
    try (var small = new SnapshotPool(1, required - 1, MIB, 4096, Optional.empty());
        var exact = new SnapshotPool(1, required, MIB, 4096, Optional.empty());
        var a = Raft.inMemory("fees").open(SUMS)) {
      var first = a.submitWithPosition(7L).position();
      assertThrows(IllegalArgumentException.class, () -> a.saveSnapshot(small, REQUEST, WAIT));
      assertTrue(a.latestSnapshotSave().isEmpty());
      assertEquals(new Saved(first, Action.ENTRIES), a.saveSnapshot(exact, REQUEST, WAIT));
    }
  }

  @Test
  void cancelWhileTheEncoderOwnsTheSlot() throws Exception {
    var entered = new CountDownLatch(1);
    var resume = new CountDownLatch(1);
    var caller = new CompletableFuture<Thread>();
    var codec =
        Codec.<Long>of(
            value -> {
              entered.countDown();
              try {
                assertTrue(resume.await(5, TimeUnit.SECONDS));
              } catch (InterruptedException interrupted) {
                Thread.currentThread().interrupt();
                throw new AssertionError(interrupted);
              }
              return Codec.int64().encode(value);
            },
            Codec.int64()::decode);
    try (var pool = slots();
        var a = Raft.inMemory("fees").open(SUMS.snapshotsWith("sum/1", codec));
        var b = Raft.inMemory("printer").open(SUMS);
        var callers = Executors.newVirtualThreadPerTaskExecutor()) {
      a.submit(7L);
      var call =
          callers.submit(() -> {
            caller.complete(Thread.currentThread());
            assertThrowsExactly(
                InterruptedException.class, () -> a.saveSnapshot(pool, REQUEST, WAIT));
            return Thread.currentThread().isInterrupted();
          });
      try {
        assertTrue(entered.await(3, TimeUnit.SECONDS));
        caller.get().interrupt();
        assertTrue(call.get());
        var print = b.submitWithPosition(2L);
        assertEquals(2L, print.result());
        var busy = assertInstanceOf(Skipped.class, b.saveSnapshot(pool, REQUEST, WAIT));
        assertEquals(Reason.FULL, busy.reason());
      } finally {
        resume.countDown();
      }
      // The next command runs only after the owner has seen the withdrawal.
      assertEquals(9L, a.submit(2L));
      assertTrue(a.latestSnapshotSave().isEmpty());
      assertInstanceOf(Saved.class, b.saveSnapshot(pool, REQUEST, WAIT));
    }
  }

  @Test
  void rejectPrivateBytesAndReleaseThePermit() throws InterruptedException {
    var calls = new AtomicInteger();
    var codec =
        Codec.<Long>of(
            value ->
                switch (calls.incrementAndGet()) {
                  case 1 -> new byte[9];
                  case 2 -> new byte[7];
                  default -> Codec.int64().encode(value);
                },
            Codec.int64()::decode);
    try (var pool = slots();
        var a = Raft.inMemory("fees").open(SUMS.snapshotsWith("sum/1", codec))) {
      var first = a.submitWithPosition(7L).position();
      assertThrows(RejectedException.class, () -> a.saveSnapshot(pool, REQUEST, WAIT));
      assertThrows(IllegalArgumentException.class, () -> a.saveSnapshot(pool, REQUEST, WAIT));
      assertTrue(a.latestSnapshotSave().isEmpty());
      assertEquals(new Saved(first, Action.ENTRIES), a.saveSnapshot(pool, REQUEST, WAIT));
      assertEquals(1, a.takeSnapshotSaves().records().size());
    }
  }

  @Test
  void shareTheRateAcrossRestart() throws InterruptedException {
    long stage = 66 * 4096;
    var pace = new SnapshotPool.Rate(stage, stage);
    var manual =
        new Request(
            TWO, Check.MANUAL, 8, 256, 4096, 4096, 0, OptionalLong.of(MIB), Optional.empty());
    try (var pool = new SnapshotPool(1, MIB, MIB, 4096, Optional.of(pace));
        var group = Simulation.group("fees").voters("a").open(SUMS);
        var other = Simulation.group("printer").voters("a").open(SUMS)) {
      var a = group.awaitLeader();
      a.submit(7L);
      long first = group.nowMillis();
      assertInstanceOf(Saved.class, a.saveSnapshot(pool, manual, WAIT));
      group.crash(a);
      var b = group.restart("a");
      b.awaitLeadership(WAIT).submit(2L);
      var wait = assertInstanceOf(Skipped.class, b.saveSnapshot(pool, manual, WAIT));
      assertEquals(Reason.PACED, wait.reason());
      var delay = wait.retryAfter().orElseThrow();
      assertEquals(first + 1000, group.nowMillis() + delay.toMillis());
      group.advanceTime(delay);
      assertInstanceOf(Saved.class, b.saveSnapshot(pool, manual, WAIT));
      var printer = other.awaitLeader();
      assertThrows(IllegalArgumentException.class, () -> printer.saveSnapshot(pool, REQUEST, WAIT));
    }
  }

  @Test
  void preserveTheSaveFailure(@TempDir Path path) throws IOException, InterruptedException {
    var local = Raft.group("fees").localPeer("a").directory(path);
    try (var pool = slots();
        var a = local.bootstrap("a").open(SUMS)) {
      var first = a.awaitLeadership(WAIT).submitWithPosition(7L).position();
      Files.createDirectory(path.resolve("quorumkit/image"));
      assertThrows(OutcomeUnknownException.class, () -> a.saveSnapshot(pool, REQUEST, WAIT));
      assertTrue(a.diagnostics().stopped());
      assertEquals(first, a.lastUpdate().orElseThrow());
      assertEquals(SnapshotSave.Result.UNCHANGED, a.latestSnapshotSave().orElseThrow().result());
    }
  }
}
