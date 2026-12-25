package org.quorumkit.paxos;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertNotEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.io.IOException;
import java.nio.file.Path;
import java.util.List;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;

@NullMarked
class ReadTest {
  private static final StateMachine<Long, Long, Long> TOTAL =
      StateMachine.returningNewState(0L, Codec.int64(), Long::sum);

  @Test
  void restartReplaysTheOldTicketWithoutStartingAnotherRead(@TempDir Path directory)
      throws IOException {
    var group = Paxos.majority("till", 1);
    var disk = Store.file(directory.resolve("till"));
    ReadBarrier first;
    try (var peer = group.create(0, disk, TOTAL)) {
      assertThrows(IllegalStateException.class, peer::beginReadBarrier);
      peer.prepare();
      peer.submit(7L);
      var step = peer.beginReadBarrier();
      first = step.startedRead().orElseThrow();
      assertEquals(0, step.submittedSlot());
      assertTrue(step.applied().isEmpty());
      assertEquals(List.of(first), step.barriers());
      assertEquals(new ReadResult<>(first, 2, 7L), peer.readThrough(first).orElseThrow());
      peer.submit(1L);
    }

    try (var peer = group.reopen(0, disk, TOTAL)) {
      assertTrue(peer.readThrough(first).isEmpty());
      var replay = peer.prepare();
      assertTrue(replay.startedRead().isEmpty());
      assertEquals(List.of(first), replay.barriers());
      assertEquals(new ReadResult<>(first, 3, 8L), peer.readThrough(first).orElseThrow());
      var next = peer.beginReadBarrier().startedRead().orElseThrow();
      assertEquals(new ReadBarrier("till", 4, 2), next);
      assertEquals(new ReadResult<>(next, 4, 8L), peer.readThrough(next).orElseThrow());
      var other = new ReadBarrier("returns", 4, 2);
      assertThrows(IllegalArgumentException.class, () -> peer.readThrough(other));
    }
  }

  @Test
  void aStaleLeaderCanAssignAReadSlotItAlreadyLost() throws IOException {
    try (var shop = new Simulation<>(Paxos.majority("till", 3), 42, TOTAL)) {
      shop.prepare(0);
      shop.drain();
      shop.isolate(0);
      shop.prepare(2);
      shop.drain();
      assertEquals(1, shop.submit(2, 5L));
      shop.drain();

      assertEquals(0L, shop.readLocal(0));
      var lost = shop.beginReadBarrier(0);
      assertEquals(1, lost.slot());
      shop.drain();
      assertTrue(shop.readThrough(0, lost).isEmpty());
      shop.healNetwork();
      shop.retry(2);
      shop.drain();
      assertEquals(5L, shop.readLocal(0));
      assertTrue(shop.readThrough(0, lost).isEmpty());
      assertThrows(IllegalStateException.class, () -> shop.beginReadBarrier(0));

      var fresh = shop.beginReadBarrier(2);
      shop.drain();
      assertEquals(5L, shop.readThrough(2, fresh).orElseThrow().state());
    }
  }

  @Test
  void losingTheSlotToAnotherReadCannotFinishTheFirst() throws IOException {
    try (var shop = new Simulation<>(Paxos.majority("till", 3), 21, TOTAL)) {
      shop.prepare(0);
      shop.drain();
      var lost = shop.beginReadBarrier(0);
      shop.dropNext();
      shop.dropNext();
      shop.prepare(1);
      shop.isolate(0);
      shop.drain();
      var other = shop.beginReadBarrier(1);
      assertEquals(lost.slot(), other.slot());
      assertNotEquals(lost, other);
      shop.duplicateNext();
      shop.drain();
      shop.healNetwork();
      shop.retry(1);
      shop.drain();
      assertTrue(shop.readThrough(0, lost).isEmpty());
      assertEquals(0L, shop.readThrough(0, other).orElseThrow().state());
    }
  }

  @Test
  void aHigherBallotCanFinishAnEarlierRead() throws IOException {
    for (var group : List.of(Paxos.majority("till", 3), new Paxos("till", 5, 4, 2))) {
      try (var shop = new Simulation<>(group, 7, TOTAL)) {
        shop.prepare(0);
        shop.drain();
        shop.submit(0, 7L);
        shop.drain();
        var read = shop.beginReadBarrier(0);
        assertTrue(shop.deliverNext());
        assertTrue(shop.readThrough(0, read).isEmpty());
        shop.crash(0);

        shop.prepare(2);
        shop.drain();
        assertEquals(new ReadResult<>(read, 2, 7L), shop.readThrough(2, read).orElseThrow());
        assertEquals(1, shop.applied(2).size());
      }
    }
  }
}
