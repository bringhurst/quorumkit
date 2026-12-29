package org.quorumkit.paxos;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;
import static org.quorumkit.paxos.VotingSets.voters;

import java.io.IOException;
import java.time.Duration;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.concurrent.TimeoutException;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.Timeout;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.registry.RegistryNetwork;

/// AD loses power. Can B and E still sell a name? Try the outage on either side of prepare.
@NullMarked
@Timeout(20)
class VotingSetsTest {
  private static final VotingSets GRID =
      new VotingSets(
          "moon",
          6,
          List.of(voters(0, 1, 2), voters(3, 4, 5)),
          List.of(voters(0, 3), voters(1, 4), voters(2, 5)));
  private static final StateMachine<Long, Long, Long> TILL =
      StateMachine.returningNewState(0L, Codec.int64(), Long::sum).snapshotsWith(Codec.int64());

  @Test
  void theCallerCanReorderAndThenForgetBothLists() throws IOException {
    var rows = new ArrayList<>(GRID.prepares().reversed());
    var columns = new ArrayList<>(GRID.accepts().reversed());
    var group = new VotingSets("moon", 6, rows, columns);
    rows.clear();
    columns.clear();
    assertEquals(GRID, group);
    assertThrows(UnsupportedOperationException.class, group.prepares()::clear);
    assertThrows(UnsupportedOperationException.class, group.accepts()::clear);

    var disk = Journal.memory();
    var other = new VotingSets("moon", 6, GRID.prepares(), List.of(10L, 17L, 36L));
    try (var a = group.create(0, disk, TILL);
        var b = other.create(1, Journal.memory(), TILL)) {
      assertTrue(b.receive(0, a.prepare().outgoing().getFirst().bytes()).outgoing().isEmpty());
      assertEquals(0, b.status().promised());
    }
    assertThrows(IllegalStateException.class, () -> other.reopen(0, disk, TILL));
    assertThrows(
        IllegalStateException.class, () -> Paxos.majority("moon", 6).reopen(0, disk, TILL));
    try (var a = GRID.reopen(0, disk, TILL)) {
      assertEquals(1, a.status().promised());
    }
  }

  @Test
  void everyFloorMustMeetEveryColumn() {
    assertThrows(IllegalArgumentException.class, () -> voters());
    assertThrows(IllegalArgumentException.class, () -> voters(2, 2));
    assertThrows(IllegalArgumentException.class, () -> voters(-1));
    assertThrows(IllegalArgumentException.class, () -> voters(64));
    assertThrows(
        IllegalArgumentException.class,
        () -> new VotingSets("moon", 6, GRID.prepares(), List.of(voters(0, 1))));

    for (var sets :
        List.of(
            List.<Long>of(),
            List.of(0L),
            List.of(64L),
            List.of(7L, 7L),
            List.of(7L, 15L),
            Collections.nCopies(65, 7L))) {
      assertThrows(
          IllegalArgumentException.class, () -> new VotingSets("moon", 6, sets, GRID.accepts()));
      assertThrows(
          IllegalArgumentException.class, () -> new VotingSets("moon", 6, GRID.accepts(), sets));
    }
  }

  @Test
  void theLastPeerCanVoteOnItsOwn() throws IOException {
    long last = voters(63);
    assertEquals(Long.MIN_VALUE, last);
    var group = new VotingSets("moon", 64, List.of(last), List.of(last));
    try (var leader = group.create(63, Journal.memory(), TILL)) {
      leader.prepare();
      assertEquals(64, leader.status().ballot());
      assertEquals(3L, leader.submit(3L).applied().getFirst().result());
    }
    var sorted = new VotingSets("moon", 64, List.of(last, 1L), List.of(last | 1));
    assertEquals(List.of(1L, last), sorted.prepares());
  }

  @Test
  void twoVotesCanFinishAnOrderAfterTheFloorCloses() throws IOException {
    for (long seed : List.of(1L, 2L, 7L, 21L, 42L, 100L, 1729L, 65537L)) {
      assertEquals(takeover(seed), takeover(seed));
    }
  }

  private static List<String> takeover(long seed) throws IOException {
    try (var shop = new Simulation<>(GRID.withCheckpoints("till/1"), seed, TILL)) {
      shop.prepare(1);
      shop.drain();

      for (int peer : List.of(0, 2, 3, 5)) {
        shop.isolate(peer);
      }
      shop.submit(1, 3L);
      shop.drain();
      assertEquals(3L, shop.readLocal(1));
      assertEquals(1, shop.saveCheckpoint(4));

      shop.crash(1);
      shop.crash(4);
      shop.restart(4);
      shop.healNetwork();

      // D needs E's checkpoint. Neither C nor F has seen the order.
      shop.prepare(3);
      shop.drain();
      assertEquals(1, shop.status(3).cut());
      assertEquals(3L, shop.readLocal(3));

      shop.isolate(0);
      shop.isolate(4);
      var ticket = shop.beginReadBarrier(3);
      shop.drain();
      assertEquals(3L, shop.readThrough(3, ticket).orElseThrow().state());
      return shop.trace();
    }
  }

  @Test
  void aWholeColumnCannotTakeOver() throws Exception {
    var wire = new RegistryNetwork();
    var disk = Journal.memory();
    try (var b = GRID.createClient(1, disk, TILL, wire);
        var e = GRID.createClient(4, Journal.memory(), TILL, wire)) {
      assertEquals(GRID, e.group());
      assertThrows(TimeoutException.class, () -> b.submit(9L, Duration.ofMillis(100)));

      try (var a = GRID.createClient(0, Journal.memory(), TILL, wire);
          var c = GRID.createClient(2, Journal.memory(), TILL, wire)) {
        assertEquals(GRID, a.group());
        assertEquals(GRID, c.group());
        assertEquals(3L, b.submit(3L));
      }
      assertEquals(3L, b.readWithQuorum());
    }
  }
}
