package org.quorumkit.raft;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertNotEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;
import static org.quorumkit.raft.ReplicaTest.SUMS;
import static org.quorumkit.raft.ReplicaTest.WAIT;

import java.time.Duration;
import java.util.List;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.Timeout;
import org.junit.jupiter.params.ParameterizedTest;
import org.junit.jupiter.params.provider.ValueSource;

@NullMarked
@Timeout(20)
class SimulationTest {
  private static final Simulation.Plan PLAN = Simulation.group("sums").voters("a", "b", "c");

  @ParameterizedTest(name = "leader crash, seed {0}")
  @ValueSource(longs = {1, 2, 7, 21, 42, 100, 1729})
  void committedPaymentsSurviveElectionAndRestart(long seed) throws InterruptedException {
    try (var group = PLAN.seed(seed).open(SUMS)) {
      var first = group.awaitLeader();
      var payment = first.submitWithPosition(7L);
      group.crash(first);
      assertThrows(IllegalStateException.class, first::readLocal);

      var next = group.awaitLeader();
      assertNotEquals(first.localPeer(), next.localPeer());
      assertEquals(7L, next.readWithQuorum());

      var back = group.restart(first.localPeer());
      assertEquals(payment.result(), back.readAtLeast(payment.position(), WAIT));
      assertThrows(NotLeaderException.class, () -> back.submit(1L));
    }
  }

  @Test
  void isolationStopsQuorumReadsAndLeavesWritesUncertain() throws InterruptedException {
    try (var group = PLAN.seed(21).open(SUMS)) {
      var first = group.awaitLeader();
      first.submit(7L);
      var old = first.requireLeadership();
      group.isolate(first.localPeer());
      var shortWait = Duration.ofMillis(30);

      assertThrows(RequestTimeoutException.class, () -> old.readWithQuorum(shortWait));
      assertThrows(OutcomeUnknownException.class, () -> old.submit(10L, shortWait));
      assertEquals(7L, first.readLocal());

      var next = group.awaitLeader();
      var payment = next.submitWithPosition(1L);
      assertEquals(8L, payment.result());
      group.healNetwork();
      assertEquals(8L, first.readAtLeast(payment.position(), WAIT));

      next.requireLeadership().transferTo(first.localPeer(), WAIT);
      assertTrue(first.awaitLeadership(WAIT).term() > old.term());
      assertThrows(NotLeaderException.class, () -> old.submit(100L));
      assertEquals(8L, first.readWithQuorum());
    }
  }

  @Test
  void learnerInstallsTheCompactedPrefixAndReopensIt() throws InterruptedException {
    try (var group = PLAN.seed(42).open(SUMS)) {
      var first = group.awaitLeader();
      first.submit(7L);
      first.saveSnapshot();
      var position = first.submitWithPosition(2L).position();

      var learner = group.startLearner("d");
      first.requireLeadership().addVoter("d", WAIT);
      assertTrue(first.status().voters().contains("d"));
      assertEquals(9L, learner.readAtLeast(position, WAIT));
      assertTrue(learner.status().snapshotIndex() > 0);

      group.crash(learner);
      assertEquals(9L, group.restart("d").readAtLeast(position, WAIT));
      first.requireLeadership().removeVoter("d", WAIT);
      assertEquals(3, first.status().voters().size());
    }
  }

  @Test
  void replayPacketSchedule() throws InterruptedException {
    assertEquals(run(42), run(42));
    assertNotEquals(run(42).get(4), run(100).get(4));
  }

  private static List<String> run(long seed) throws InterruptedException {
    try (var group = PLAN.seed(seed).open(SUMS)) {
      group.awaitLeader().submit(1L);
      group.isolate("b");
      group.advanceTime(Duration.ofSeconds(2));
      group.healNetwork();
      assertEquals(1L, group.awaitLeader().readWithQuorum());
      return group.trace();
    }
  }
}
