package org.quorumkit.raft;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;
import static org.quorumkit.raft.ReplicaTest.SUMS;
import static org.quorumkit.raft.ReplicaTest.WAIT;

import java.nio.file.Path;
import java.time.Duration;
import java.util.Optional;
import java.util.OptionalLong;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;
import org.quorumkit.raft.SnapshotPlan.Action;
import org.quorumkit.raft.SnapshotPolicy.Check;

/// Can an age limit wake a quiet fee book before the next entry arrives?
@NullMarked
class SnapshotPolicyTest {
  private static final SnapshotPolicy TIMED =
      new SnapshotPolicy(
          OptionalLong.empty(), OptionalLong.of(32), Optional.of(Duration.ofMillis(10)), 2);

  @Test
  void keepTheFirstChangeTime() throws InterruptedException {
    try (var group = Simulation.group("fees").voters("a").open(SUMS)) {
      var a = group.awaitLeader();
      a.submit(7L);
      a.saveSnapshot();
      assertEquals(Action.UNCHANGED, a.planSnapshot(TIMED, Check.MANUAL).action());
      var fee = a.submitWithPosition(2L).position();
      long start = group.nowMillis();
      group.advanceTime(Duration.ofMillis(9));
      var early = a.planSnapshot(TIMED, Check.ROUTINE);
      assertFalse(early.due());
      assertEquals(Action.MISSING_BYTES, early.action());
      assertEquals(start + 10, early.deadlineMillis().orElseThrow());
      assertEquals(start, early.usage().oldestMillis().orElseThrow());
      assertEquals(fee.index(), early.usage().latestChange().orElseThrow());
      assertEquals(1, early.usage().sinceSnapshot().entries());
      assertTrue(early.usage().sinceSnapshot().bytes().isEmpty());
      assertTrue(a.planSnapshot(TIMED, Check.PRESSURE).due());
      assertEquals(start + 9, group.nowMillis());

      group.advanceTime(Duration.ofMillis(1));
      var due = a.planSnapshot(TIMED, Check.ROUTINE);
      assertEquals(Action.AGE, due.action());
      assertTrue(due.due());
      assertTrue(due.deadlineMillis().isEmpty());
      assertEquals(early.usage(), due.usage());
      assertEquals(1, a.takeSnapshotSaves().records().size());

      group.crash(a);
      var back = group.restart("a");
      var waiting = back.planSnapshot(TIMED, Check.ROUTINE);
      assertEquals(1, waiting.usage().waiting().entries());
      assertTrue(waiting.usage().latestChange().isEmpty());
      assertEquals(9L, back.readAtLeast(fee, WAIT));
      var recovered = back.planSnapshot(TIMED, Check.ROUTINE);
      assertEquals(Action.RECOVERED, recovered.action());
      assertTrue(recovered.usage().oldestMillis().isEmpty());
      assertEquals(fee.index(), recovered.usage().latestChange().orElseThrow());
      assertTrue(back.latestSnapshotSave().isEmpty());
    }
  }

  @Test
  void includeHeadersOnDisk(@TempDir Path disk) throws InterruptedException {
    var group = Raft.group("fees").localPeer("a").directory(disk);
    try (var a = group.bootstrap("a").open(SUMS)) {
      var fee = a.awaitLeadership(WAIT).submitWithPosition(7L).position();
      var policy =
          new SnapshotPolicy(OptionalLong.empty(), OptionalLong.of(56), Optional.empty(), 1);
      var sample = a.planSnapshot(policy, Check.ROUTINE);
      assertEquals(Action.BYTES, sample.action());
      assertEquals(fee.index(), sample.usage().applied());
      assertEquals(56, sample.usage().sinceSnapshot().bytes().orElseThrow());
      assertEquals(0, sample.usage().waiting().bytes().orElseThrow());
      assertTrue(a.latestSnapshotSave().isEmpty());
      assertEquals(Action.WAIT, a.planSnapshot(new SnapshotPolicy(), Check.ROUTINE).action());
    }
  }

  @Test
  void rejectInvalidThresholds() {
    for (var age :
        new Duration[] {Duration.ZERO, Duration.ofNanos(1), Duration.ofSeconds(Long.MAX_VALUE)}) {
      assertThrows(
          IllegalArgumentException.class,
          () ->
              new SnapshotPolicy(OptionalLong.empty(), OptionalLong.empty(), Optional.of(age), 1));
    }
    for (long limit : new long[] {-1, 0, Long.MAX_VALUE}) {
      assertThrows(
          IllegalArgumentException.class,
          () ->
              new SnapshotPolicy(
                  OptionalLong.of(limit), OptionalLong.empty(), Optional.empty(), 1));
    }
  }
}
