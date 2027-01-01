package org.quorumkit.raft;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertInstanceOf;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;
import static org.quorumkit.raft.ReplicaTest.SUMS;
import static org.quorumkit.raft.ReplicaTest.WAIT;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.time.Duration;
import java.util.Optional;
import java.util.OptionalLong;
import java.util.concurrent.atomic.AtomicInteger;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.Timeout;
import org.junit.jupiter.api.io.TempDir;
import org.quorumkit.machine.Codec;
import org.quorumkit.raft.SnapshotPlan.Action;
import org.quorumkit.raft.SnapshotSchedule.State;

/// A receives one fee just before closing time. With no more commands, what wakes the encoder?
@NullMarked
@Timeout(20)
class SnapshotTimerTest {
  private static final int MIB = 1 << 20;
  private static final Duration TICK = Duration.ofMillis(1);
  private static final SnapshotPolicy AGE =
      new SnapshotPolicy(
          OptionalLong.empty(), OptionalLong.empty(), Optional.of(Duration.ofMillis(10)), 100);
  private static final SnapshotPolicy COUNT =
      new SnapshotPolicy(OptionalLong.of(2), OptionalLong.empty(), Optional.empty(), 1);

  private static SnapshotPool pool() {
    return new SnapshotPool(1, MIB, MIB, 4096, Optional.empty());
  }

  private static SnapshotPool.Request request(SnapshotPolicy policy, long free) {
    return new SnapshotPool.Request(
        policy,
        SnapshotPolicy.Check.ROUTINE,
        8,
        256,
        4096,
        4096,
        0,
        OptionalLong.of(free),
        Optional.empty());
  }

  @Test
  void keepTheFirstQueuedCheck() {
    var clock = new Timeline();
    var timer = new SnapshotTimer(clock, () -> false);
    var calls = new AtomicInteger();
    try {
      // The first fee is already queued. Processing it cannot move the
      // check behind every later fee at this tick.
      clock.post(timer::changed);
      timer.start(
          100,
          () -> {
            calls.incrementAndGet();
            return new SnapshotPool.Skipped(
                SnapshotPool.Reason.UNCHANGED, Optional.empty(), Optional.empty());
          });
      clock.post(() -> assertEquals(1, calls.get()));
      clock.runUntil(0, () -> false);
      assertEquals(1, calls.get());
    } finally {
      timer.stop();
      clock.shutdown();
    }
  }

  @Test
  void quietBook() throws InterruptedException {
    try (var pool = pool();
        var group = Simulation.group("fees").voters("a").open(SUMS)) {
      var a = group.awaitLeader();
      assertEquals(State.OFF, a.snapshotSchedule().state());
      a.scheduleSnapshots(pool, request(AGE, MIB), WAIT);
      a.submit(7L);
      long first = group.nowMillis();
      group.advanceTime(Duration.ofMillis(4));
      assertEquals(first + 10, a.snapshotSchedule().nextMillis().orElseThrow());
      var fee = a.submitWithPosition(2L).position();
      group.advanceTime(Duration.ofMillis(5));
      assertTrue(a.latestSnapshotSave().isEmpty());
      assertEquals(first + 10, a.snapshotSchedule().nextMillis().orElseThrow());

      group.advanceTime(TICK);
      var saved = a.snapshotSchedule();
      assertEquals(State.IDLE, saved.state());
      assertEquals(new SnapshotPool.Saved(fee, Action.AGE), saved.last().orElseThrow());
      var save = a.latestSnapshotSave().orElseThrow();
      assertEquals(first + 10, save.ownerMillis());
      assertEquals(Action.AGE, save.trigger());
      group.advanceTime(Duration.ofSeconds(1));
      assertEquals(1, a.takeSnapshotSaves().records().size());
      group.crash(a);
      assertEquals(State.STOPPED, a.snapshotSchedule().state());
      assertEquals(saved.last(), a.snapshotSchedule().last());
      var back = group.restart("a");
      assertEquals(9L, back.readLocal());
      assertEquals(State.OFF, back.snapshotSchedule().state());
      assertTrue(back.latestSnapshotSave().isEmpty());
    }
  }

  @Test
  void replaceAndCancel() throws InterruptedException {
    try (var pool = pool();
        var group = Simulation.group("fees").voters("a").open(SUMS)) {
      var a = group.awaitLeader();
      a.scheduleSnapshots(pool, request(AGE, MIB), WAIT);
      a.submit(7L);
      group.advanceTime(TICK);
      a.stopSnapshots();
      group.advanceTime(Duration.ofMillis(30));
      assertTrue(a.latestSnapshotSave().isEmpty());
      assertEquals(State.OFF, a.snapshotSchedule().state());

      // Replacing the check sees work that applied during the pause.
      a.scheduleSnapshots(pool, request(COUNT, 4096), WAIT);
      group.advanceTime(TICK);
      assertEquals(State.NEED_SPACE, a.snapshotSchedule().state());
      var low =
          assertInstanceOf(SnapshotPool.Skipped.class, a.snapshotSchedule().last().orElseThrow());
      assertEquals(SnapshotPool.Reason.RESERVE, low.reason());
      var second = a.submitWithPosition(2L).position();
      group.advanceTime(TICK);
      assertTrue(a.latestSnapshotSave().isEmpty());
      a.scheduleSnapshots(pool, request(COUNT, MIB), WAIT);
      group.advanceTime(TICK);
      assertEquals(
          new SnapshotPool.Saved(second, Action.ENTRIES),
          a.snapshotSchedule().last().orElseThrow());
    }
  }

  @Test
  void expirationWinsTheAgeTie() throws InterruptedException {
    try (var pool = pool();
        var group = Simulation.group("fees").voters("a").open(SUMS)) {
      var a = group.awaitLeader();
      var first = a.submitWithPosition(7L).position();
      a.scheduleSnapshots(pool, request(AGE, MIB), Duration.ofMillis(10));
      group.advanceTime(Duration.ofMillis(10));
      assertEquals(State.NEED_SPACE, a.snapshotSchedule().state());
      assertTrue(a.latestSnapshotSave().isEmpty());
      a.scheduleSnapshots(pool, request(AGE, MIB), WAIT);
      group.advanceTime(TICK);
      assertEquals(
          new SnapshotPool.Saved(first, Action.AGE), a.snapshotSchedule().last().orElseThrow());
    }
  }

  @Test
  void brokenCodecNeedsAnOperator() throws InterruptedException {
    var encodes = new AtomicInteger();
    var codec =
        Codec.<Long>of(
            value -> {
              if (encodes.incrementAndGet() == 1) {
                throw new IllegalArgumentException("Invalid book");
              }
              return Codec.int64().encode(value);
            },
            Codec.int64()::decode);
    try (var pool = pool();
        var group = Simulation.group("fees").voters("a").open(SUMS.snapshotsWith("sum/1", codec))) {
      var a = group.awaitLeader();
      a.scheduleSnapshots(pool, request(COUNT, MIB), WAIT);
      a.submit(7L);
      group.advanceTime(TICK);
      assertEquals(State.PAUSED, a.snapshotSchedule().state());
      assertEquals(9L, a.submit(2L));
      group.advanceTime(Duration.ofSeconds(1));
      assertEquals(1, encodes.get());
      assertTrue(a.latestSnapshotSave().isEmpty());
      a.scheduleSnapshots(pool, request(COUNT, MIB), WAIT);
      group.advanceTime(TICK);
      assertEquals(2, encodes.get());
      assertEquals(3, a.status().snapshotIndex());
    }
  }

  @Test
  void retryOneStagePerSecond() throws InterruptedException {
    long stage = 66 * 4096;
    var pace = new SnapshotPool.Rate(stage, stage);
    try (var pool = new SnapshotPool(1, MIB, MIB, 4096, Optional.of(pace));
        var group = Simulation.group("fees").voters("a").open(SUMS)) {
      var a = group.awaitLeader();
      a.scheduleSnapshots(pool, request(COUNT, MIB), WAIT);
      var one = a.submitWithPosition(7L).position();
      long start = group.nowMillis();
      group.advanceTime(TICK);
      assertEquals(one.index(), a.status().snapshotIndex());
      a.submit(2L);
      a.submit(1L);
      group.advanceTime(TICK);
      var paced = a.snapshotSchedule();
      assertEquals(start + 1000, paced.nextMillis().orElseThrow());
      assertEquals(
          SnapshotPool.Reason.PACED,
          assertInstanceOf(SnapshotPool.Skipped.class, paced.last().orElseThrow()).reason());
      var last = a.submitWithPosition(3L).position();
      group.advanceTime(Duration.ofMillis(997));
      assertEquals(paced, a.snapshotSchedule());
      group.advanceTime(TICK);
      assertEquals(last.index(), a.status().snapshotIndex());
      assertEquals(2, a.takeSnapshotSaves().records().size());
    }
  }

  @Test
  void manualSaveCancelsAgeAndRestartRechecksTheSuffix() throws InterruptedException {
    try (var pool = pool();
        var group = Simulation.group("fees").voters("a").open(SUMS)) {
      var a = group.awaitLeader();
      a.scheduleSnapshots(pool, request(AGE, MIB), WAIT);
      a.submit(7L);
      group.advanceTime(TICK);
      a.saveSnapshot();
      group.advanceTime(Duration.ofMillis(20));
      assertEquals(1, a.takeSnapshotSaves().records().size());
      a.submit(2L);
      group.crash(a);

      // The recovered fee has no time on the new owner. Request a cut
      // as soon as the next election commits the suffix.
      var back = group.restart("a");
      back.scheduleSnapshots(pool, request(AGE, MIB), WAIT);
      back.awaitLeadership(WAIT);
      group.advanceTime(TICK);
      var saved =
          assertInstanceOf(SnapshotPool.Saved.class, back.snapshotSchedule().last().orElseThrow());
      assertEquals(Action.RECOVERED, saved.trigger());
      assertEquals(back.status().appliedIndex(), saved.cut().index());
      assertEquals(9L, back.readLocal());
    }
  }

  @Test
  void failedWriterStopsTheAlarm(@TempDir Path path) throws InterruptedException, IOException {
    var local = Raft.group("fees").localPeer("a").directory(path);
    try (var pool = pool();
        var a = local.bootstrap("a").open(SUMS)) {
      a.awaitLeadership(WAIT);
      Files.createDirectory(path.resolve("quorumkit/image"));
      a.scheduleSnapshots(pool, request(COUNT, MIB), WAIT);
      var first = a.submitWithPosition(7L).position();
      assertThrows(IllegalStateException.class, () -> a.requestSnapshot(first.index()));
      assertEquals(State.STOPPED, a.snapshotSchedule().state());
      assertEquals(first, a.lastUpdate().orElseThrow());
      assertEquals(SnapshotSave.Result.UNCHANGED, a.latestSnapshotSave().orElseThrow().result());
    }
  }

  @Test
  void diskByteLimit(@TempDir Path path) throws InterruptedException {
    var policy = new SnapshotPolicy(OptionalLong.empty(), OptionalLong.of(56), Optional.empty(), 1);
    var local = Raft.group("fees").localPeer("a").directory(path);
    try (var pool = pool();
        var a = local.bootstrap("a").open(SUMS)) {
      a.awaitLeadership(WAIT);
      assertThrows(
          IllegalArgumentException.class,
          () -> a.scheduleSnapshots(pool, request(policy, MIB), Duration.ZERO));
      a.scheduleSnapshots(pool, request(policy, MIB), WAIT);
      var first = a.submitWithPosition(7L).position();
      // This call reaches the owner after the queued threshold check.
      assertEquals(SnapshotInterest.Place.COVERED, a.requestSnapshot(first.index()).place());
      assertEquals(
          new SnapshotPool.Saved(first, Action.BYTES), a.snapshotSchedule().last().orElseThrow());
    }
    try (var back = local.open(SUMS)) {
      assertEquals(7L, back.readLocal());
    }
  }
}
