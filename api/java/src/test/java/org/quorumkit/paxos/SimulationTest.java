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
    try (var shop = new Simulation<>(Paxos.majority("shop", 3), seed, TOTAL)) {
      try {
        shop.prepare(0);
        shop.drain();
        assertEquals(1, shop.submit(0, 7L));
        assertTrue(shop.deliverNext());
        assertTrue(shop.applied(0).isEmpty());
        shop.crash(0);

        // Either peer could have the other vote. The takeover needs both.
        shop.prepare(2);
        shop.duplicateNext();
        shop.drain();
        assertEquals(7L, shop.readLocal(2));
        assertEquals(2, shop.submit(2, 5L));
        shop.drain();

        shop.restart(0);
        shop.retry(2);
        shop.drain();
        for (int peer = 0; peer < 3; peer++) {
          assertEquals(12L, shop.readLocal(peer));
          assertEquals(shop.applied(2), shop.applied(peer));
        }
        return shop.trace();
      } catch (AssertionError | IOException | RuntimeException failure) {
        throw new AssertionError(String.join("\n", shop.trace()), failure);
      }
    }
  }

  @Test
  void aLearnerCanChangeSourcesWithoutTakingOver() throws IOException {
    try (var shop = new Simulation<>(Paxos.majority("shop", 3), 42, TOTAL)) {
      shop.prepare(0);
      assertThrows(IllegalStateException.class, () -> shop.catchUp(0, 1));
      shop.drain();
      shop.isolate(2);
      shop.submit(0, 7L);
      shop.drain();
      shop.healNetwork();

      assertThrows(IllegalStateException.class, () -> shop.catchUp(0, 1));
      for (int invalid : List.of(-1, 2, 3)) {
        assertThrows(IllegalArgumentException.class, () -> shop.catchUp(2, invalid));
      }
      shop.catchUp(2, 1);
      shop.drain();
      assertEquals(0L, shop.readLocal(2));
      shop.catchUp(2, 0);
      shop.drain();
      assertEquals(7L, shop.readLocal(2));
      assertEquals(Status.Phase.FOLLOWER, shop.status(2).phase());
      assertEquals(Status.Phase.LEADER, shop.status(0).phase());
    }
  }

  @Test
  void fivePeersCanChooseWithTwoOnlineAfterFourPrepare() throws IOException {
    var group = new Paxos("shop", 5, 4, 2);
    try (var shop = new Simulation<>(group, 23, TOTAL)) {
      shop.prepare(0);
      shop.dropNext();
      shop.drain();
      assertEquals(Status.Phase.LEADER, shop.status(0).phase());

      shop.isolate(2);
      shop.isolate(3);
      shop.isolate(4);
      shop.submit(0, 5L);
      shop.drain();
      assertEquals(5L, shop.readLocal(1));
      assertEquals(0L, shop.readLocal(4));
      shop.crash(0);
      shop.prepare(1);
      shop.drain();
      assertEquals(Status.Phase.PREPARING, shop.status(1).phase());

      shop.healNetwork();
      shop.retry(1);
      shop.drain();
      assertEquals(Status.Phase.LEADER, shop.status(1).phase());
      assertEquals(5L, shop.readLocal(4));
    }
  }
}
