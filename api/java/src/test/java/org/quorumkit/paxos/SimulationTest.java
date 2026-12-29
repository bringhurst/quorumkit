package org.quorumkit.paxos;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.io.IOException;
import java.util.List;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;

@NullMarked
class SimulationTest {
  private static final StateMachine<Long, Long, Long> TOTAL =
      StateMachine.returningNewState(0L, Codec.int64(), Long::sum);

  @Test
  void replayTheLostReceipt() throws IOException {
    for (long seed : List.of(1L, 2L, 7L, 21L, 42L, 100L, 1729L)) {
      var first = recover(seed);
      assertEquals(first, recover(seed), "seed " + seed);
    }
  }

  private static List<String> recover(long seed) throws IOException {
    try (var desks = new Simulation<>(Paxos.majority("fees", 3), seed, TOTAL)) {
      try {
        desks.prepare(0);
        desks.drain();
        assertEquals(1, desks.submit(0, 7L));
        assertTrue(desks.deliverNext());
        assertTrue(desks.applied(0).isEmpty());
        desks.crash(0);

        // Either peer could have the other vote. The takeover needs both.
        desks.prepare(2);
        desks.duplicateNext();
        desks.drain();
        assertEquals(7L, desks.readLocal(2));
        assertEquals(2, desks.submit(2, 5L));
        desks.drain();

        desks.restart(0);
        desks.retry(2);
        desks.drain();
        for (int peer = 0; peer < 3; peer++) {
          assertEquals(12L, desks.readLocal(peer));
          assertEquals(desks.applied(2), desks.applied(peer));
        }
        return desks.trace();
      } catch (AssertionError | IOException | RuntimeException failure) {
        throw new AssertionError(String.join("\n", desks.trace()), failure);
      }
    }
  }

  @Test
  void aLearnerCanChangeSourcesWithoutTakingOver() throws IOException {
    try (var desks = new Simulation<>(Paxos.majority("fees", 3), 42, TOTAL)) {
      desks.prepare(0);
      assertThrows(IllegalStateException.class, () -> desks.catchUp(0, 1));
      desks.drain();
      desks.isolate(2);
      desks.submit(0, 7L);
      desks.drain();
      desks.healNetwork();

      assertThrows(IllegalStateException.class, () -> desks.catchUp(0, 1));
      for (int invalid : List.of(-1, 2, 3)) {
        assertThrows(IllegalArgumentException.class, () -> desks.catchUp(2, invalid));
      }
      desks.catchUp(2, 1);
      desks.drain();
      assertEquals(0L, desks.readLocal(2));
      desks.catchUp(2, 0);
      desks.drain();
      assertEquals(7L, desks.readLocal(2));
      assertEquals(Status.Phase.FOLLOWER, desks.status(2).phase());
      assertEquals(Status.Phase.LEADER, desks.status(0).phase());
    }
  }

  @Test
  void fivePeersCanChooseWithTwoOnlineAfterFourPrepare() throws IOException {
    var group = new Paxos("fees", 5, 4, 2);
    try (var desks = new Simulation<>(group, 23, TOTAL)) {
      desks.prepare(0);
      desks.dropNext();
      desks.drain();
      assertEquals(Status.Phase.LEADER, desks.status(0).phase());

      desks.isolate(2);
      desks.isolate(3);
      desks.isolate(4);
      desks.submit(0, 5L);
      desks.drain();
      assertEquals(5L, desks.readLocal(1));
      assertEquals(0L, desks.readLocal(4));
      desks.crash(0);
      desks.prepare(1);
      desks.drain();
      assertEquals(Status.Phase.PREPARING, desks.status(1).phase());

      desks.healNetwork();
      desks.retry(1);
      desks.drain();
      assertEquals(Status.Phase.LEADER, desks.status(1).phase());
      assertEquals(5L, desks.readLocal(4));
    }
  }
}
