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
import org.quorumkit.machine.Codec;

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

  // Four route characters in "sums", two one-byte peer names and
  // three voters at the cut. The route costs 27 bytes and the checked
  // image adds 72, including the eight-byte format name and checksum.
  private static final int STATE_BYTES = 1 << 20;
  private static final int PACKET_BYTES = STATE_BYTES + 99;

  @Test
  void chargeOnlyTheMatchingSnapshot() throws InterruptedException {
    var usual = ferry(0);
    assertEquals(usual, ferry(PACKET_BYTES + 1));
    var delayed = ferry(PACKET_BYTES);
    assertNotEquals(usual, delayed);
    assertEquals(delayed, ferry(PACKET_BYTES));
  }

  private static List<String> ferry(int minimum) throws InterruptedException {
    var machine =
        SUMS.snapshotsWith(
            "padded/1",
            Codec.of(
                value -> {
                  var data = new byte[STATE_BYTES];
                  data[0] = value.byteValue();
                  return data;
                },
                data -> {
                  assertEquals(STATE_BYTES, data.length);
                  return (long) data[0];
                }));
    var network = new SimulatedNetwork();
    try (var group = PLAN.seed(42).openOn(network, machine);
        var pool = new TransferPool(1, 476L << 20, 6, Duration.ofMillis(500))) {
      var first = group.awaitLeader();
      first.shareSnapshotTransfers(pool);
      if (minimum > 0) {
        group.limitSnapshots(
            new SimulatedNetwork.SnapshotLink(first.localPeer(), "d", minimum, 3 << 20));
      }
      var seven = first.submitWithPosition(7L).position();
      // A majority can answer while the third voter still needs the
      // prefix. Let all three apply it so only D needs the image.
      for (var voter : List.of("a", "b", "c")) {
        assertEquals(7L, group.peer(voter).readAtLeast(seven, WAIT));
      }

      first.saveSnapshot();
      var nine = first.submitWithPosition(2L).position();
      var learner = group.startLearner("d");
      long before = network.nowMillis();
      var added = first.requireLeadership().addVoter("d", WAIT);
      assertEquals(9L, learner.readAtLeast(added, WAIT));
      assertEquals(1, first.snapshotTransfers().encoded());
      assertEquals(PACKET_BYTES, first.snapshotTransfers().requestBytes());
      assertEquals(1, learner.installations().activated());
      assertEquals(seven.index(), learner.status().snapshotIndex());
      assertEquals(nine, learner.lastUpdate().orElseThrow());

      // Round up the entire packet at 3 MiB/s. These 334 ms precede
      // propagation, the install reply and the remaining log entries.
      var offers = group.trace().stream().filter(line -> line.contains(" offer ")).toList();
      if (minimum == PACKET_BYTES) {
        assertEquals(1, offers.size());
        assertTrue(offers.getFirst().endsWith(" d bytes " + PACKET_BYTES + " ms 334"));
        assertTrue(network.nowMillis() - before > 334);
      } else {
        assertTrue(offers.isEmpty());
      }

      group.crash(learner);
      var back = group.restart("d");
      assertEquals(9L, back.readAtLeast(nine, WAIT));
      assertEquals(1, back.installations().reopened());
      assertEquals(0, back.installations().activated());
      return group.trace();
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
