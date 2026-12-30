package org.quorumkit.paxos;

import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.List;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.paxos.fast.FastPaxos;
import org.quorumkit.paxos.ring.Unicast;

@NullMarked
class ExchangeTest {
  @Test
  void onlyOneProcessCanTakeTheNextTurn(@TempDir Path directory) throws Exception {
    var group = Paxos.majority("drawing", 1);
    var votes = Files.createDirectory(directory.resolve("votes"));
    var disk = Journal.directory(votes);
    var machine = StateMachine.returningNewState("Gale", Codec.utf8(), (before, name) -> name);

    try (var peer = group.create(0, disk, machine)) {
      peer.prepare();
      peer.submit("Steve");
      assertThrows(IOException.class, () -> group.reopen(0, Journal.directory(votes), machine));

      // A rejected open through a second name must leave the first owner's lock intact.
      var parent = Files.createSymbolicLink(directory.resolve("alias"), directory);
      var alias = Journal.directory(parent.resolve("votes"));
      assertThrows(IOException.class, () -> group.create(0, alias, machine));
      exchange(directory, "locked");
    }

    exchange(directory, "1");
    try (var peer = group.reopen(0, disk, machine)) {
      assertEquals(2, peer.status().promised());
      assertEquals(
          List.of("Steve", ""),
          peer.prepare().applied().stream().map(Step.Applied::command).toList());
      assertEquals(3, peer.submit("羽").submittedSlot());
      exchange(directory, "locked");
    }

    exchange(directory, "3");
    try (var peer = group.reopen(0, disk, machine)) {
      assertEquals(4, peer.status().promised());
      var names = peer.prepare().applied().stream().map(Step.Applied::command).toList();
      assertEquals(List.of("Steve", "", "羽", "Shirley"), names);
      assertEquals(5, peer.status().ballot());
    }
  }

  @Test
  void handTheCheckpointAndSuffixToTheNextOwner(@TempDir Path home) throws Exception {
    var group = Paxos.majority("file", 1).withCheckpoints("names/1");
    var disk = Journal.directory(Files.createDirectory(home.resolve("votes")));
    var names =
        StateMachine.returningNewState("", Codec.utf8(), String::concat)
            .snapshotsWith("names/1", Codec.utf8());
    try (var peer = group.create(0, disk, names)) {
      peer.prepare();
      peer.submit("羽\0");
      assertEquals(1, peer.saveCheckpoint());
      peer.beginReadBarrier();
      peer.submit("Steve");
    }

    exchange(home, "checkpoint");
    try (var peer = group.reopen(0, disk, names)) {
      assertEquals(2, peer.status().promised());
      assertEquals(3, peer.status().cut());
      assertEquals("羽\0Steve", peer.readLocal());
      assertEquals(
          List.of(new Step.Applied<>(4, "Gale", "羽\0SteveGale")), peer.prepare().applied());
      assertEquals(5, peer.submit("").submittedSlot());
    }
  }

  @Test
  void theFourthMatchingVoteComesFromCpp(@TempDir Path home) throws Exception {
    var group = new FastPaxos("鵝", 5, 3, 3, 4);
    var disk = Store.file(home.resolve("votes"));
    var names = StateMachine.returningNewState("Gale", Codec.utf8(), (before, name) -> name);
    try (var a = group.create(0, Store.memory(), names);
        var b = group.create(1, Store.memory(), names);
        var c = group.create(2, Store.memory(), names);
        var d = group.create(3, Store.memory(), names)) {
      var ask = a.openFast();
      a.receive(1, to(b.receive(0, to(ask, 1)), 0));
      var invite = a.receive(2, to(c.receive(0, to(ask, 2)), 0));
      b.receive(0, to(invite, 1));
      c.receive(0, to(invite, 2));
      d.receive(0, to(invite, 3));
      a.propose(1, "羽\0");
      a.receive(1, to(b.propose(1, "Shirley"), 0));
      a.receive(2, to(c.propose(1, "羽\0"), 0));
      a.receive(3, to(d.propose(1, "羽\0"), 0));
      assertEquals("Gale", a.readLocal());

      var last = to(invite, 4);
      try (var e = group.create(4, disk, names)) {
        assertEquals(0, e.status().accepted());
        Files.write(home.resolve("vote"), last);
      }
      exchange(home, "fast");
      var reply = Files.readAllBytes(home.resolve("notice"));
      assertEquals("羽\0", a.receive(4, reply).applied().getFirst().command());

      try (var e = group.reopen(4, disk, names)) {
        assertEquals(1, e.status().accepted());
        assertArrayEquals(reply, to(e.receive(0, last), 0));
        assertEquals(0, e.propose(1, "Shirley").outgoing().size());
      }
    }
  }

  @Test
  void completeTheColumnInCpp(@TempDir Path directory) throws Exception {
    var grid = new VotingSets("鵝", 6, List.of(56L, 7L), List.of(36L, 9L, 18L));
    completeColumn(Files.createDirectory(directory.resolve("full")), grid);
    completeColumn(
        Files.createDirectory(directory.resolve("compact")), grid.withCheckpoints("names/1"));
  }

  private static void completeColumn(Path home, VotingSets group) throws Exception {
    boolean compact = group.checkpointFormat().isPresent();
    var disk = Journal.directory(Files.createDirectory(home.resolve("votes")));
    var names =
        StateMachine.returningNewState("Gale", Codec.utf8(), (before, name) -> name)
            .snapshotsWith("names/1", Codec.utf8());
    try (var a = group.create(0, Journal.memory(), names);
        var b = group.create(1, Journal.memory(), names);
        var c = group.create(2, Journal.memory(), names)) {
      var prepare = b.prepare();
      b.receive(0, to(a.receive(1, to(prepare, 0)), 1));
      b.receive(2, to(c.receive(1, to(prepare, 2)), 1));
      var request = to(b.submit("羽\0"), 4);
      try (var e = group.create(4, disk, names)) {
        assertEquals(0, e.status().promised());
        Files.write(home.resolve("vote"), request);
      }

      exchange(home, compact ? "grid-checkpoint" : "grid");
      var vote = Files.readAllBytes(home.resolve("notice"));
      try (var e = group.reopen(4, disk, names)) {
        assertEquals(2, e.status().promised());
        assertArrayEquals(vote, to(e.receive(1, request), 1));
        var decision = b.receive(4, vote);
        assertEquals("羽\0", decision.applied().getFirst().command());
        e.receive(1, to(decision, 4));
        assertEquals("羽\0", e.readLocal());
        if (compact) {
          assertEquals(1, e.saveCheckpoint());
        }
      }
    }

    try (var e = group.reopen(4, disk, names)) {
      assertEquals(2, e.status().promised());
      assertEquals(compact ? "羽\0" : "Gale", e.readLocal());
    }
  }

  // A read marker advances the cut without changing the ledger. Both copies have the same checksum.
  // Can a late page for slot one complete a transfer through slot two? See CopyId in records.hpp.
  @Test
  void loseTheSourceWithTheLastPageInFlight(@TempDir Path home) throws Exception {
    var group = Paxos.majority("book", 3).withCheckpoints("names/1");
    var disk = Journal.directory(Files.createDirectory(home.resolve("votes")));
    var ledger =
        StateMachine.returningNewState("Gale", Codec.utf8(), (before, name) -> name.repeat(65537))
            .snapshotsWith("names/1", Codec.utf8());
    try (var c = group.create(2, Journal.memory(), ledger)) {
      byte[] late;
      try (var a = group.create(0, Journal.memory(), ledger);
          var b = group.create(1, disk, ledger)) {
        a.receive(1, to(b.receive(0, to(a.prepare(), 1)), 0));
        var vote = b.receive(0, to(a.submit("x"), 1));
        b.receive(0, to(a.receive(1, to(vote, 0)), 1));
        assertEquals(1, b.saveCheckpoint());

        var marker = b.receive(0, to(a.beginReadBarrier(), 1));
        b.receive(0, to(a.receive(1, to(marker, 0)), 1));
        var fetch = lastPageRequest(b, c);
        late = to(b.receive(2, fetch), 2);
        assertArrayEquals(fetch, to(c.retry(), 1));
        Files.write(home.resolve("vote"), fetch);
        assertEquals(2, b.saveCheckpoint());
      }

      exchange(home, "lost-page");
      try (var b = group.reopen(1, disk, ledger)) {
        assertEquals(5, b.status().promised());
        var fetch = lastPageRequest(b, c);
        assertTrue(c.receive(1, late).outgoing().isEmpty());
        assertEquals(Status.Phase.PREPARING, c.status().phase());
        assertEquals("Gale", c.readLocal());
        assertArrayEquals(fetch, to(c.retry(), 1));

        c.receive(1, to(b.receive(2, fetch), 2));
        assertEquals(2, c.status().cut());
        assertEquals("x".repeat(65537), c.readLocal());
        assertEquals(3, c.submit("y").submittedSlot());
      }
    }
  }

  private static byte[] lastPageRequest(
      Replica<String, String, String> b, Replica<String, String, String> c) throws IOException {
    var promise = b.receive(2, to(c.prepare(), 1));
    var fetch = c.receive(1, to(promise, 2));
    var first = b.receive(2, to(fetch, 1));
    return to(c.receive(1, to(first, 2)), 1);
  }

  private static byte[] to(Step<String, String> step, int peer) {
    return step.outgoing().stream()
        .filter(packet -> packet.to() == peer)
        .findFirst()
        .orElseThrow()
        .bytes();
  }

  @Test
  void reopenTheTerminalVoterOnEachSideOfItsSave(@TempDir Path home) throws Exception {
    var ring = new Unicast("book", 3);
    var disk = Store.file(home.resolve("votes"));
    var names = StateMachine.returningNewState("Gale", Codec.utf8(), (before, name) -> name);
    try (var a = ring.create(0, Store.memory(), names);
        var c = ring.create(2, Store.memory(), names)) {
      byte[] vote;
      try (var b = ring.create(1, disk, names)) {
        var prepare = a.propose(List.of(0, 1, 2), "羽\0");
        var promise = b.receive(0, prepare.outgoing().getFirst().bytes());
        vote = a.receive(1, promise.outgoing().getFirst().bytes()).outgoing().getFirst().bytes();
        Files.write(home.resolve("vote"), vote);
        exchange(home, "drawing-locked");
      }

      exchange(home, "ring");
      var notice = Files.readAllBytes(home.resolve("notice"));
      try (var b = ring.reopen(1, disk, names)) {
        assertEquals(1, b.status().accepted());
        assertEquals(List.of(0, 1, 2), b.status().path());
        var again = b.receive(0, vote);
        assertEquals(List.of(0, 1), again.passed());
        assertArrayEquals(notice, again.outgoing().getFirst().bytes());
        var relay = c.receive(1, notice);
        var won = a.receive(2, relay.outgoing().getFirst().bytes());
        assertEquals("羽\0", won.applied().getFirst().command());
      }
    }
  }

  private static void exchange(Path directory, String turn)
      throws IOException, InterruptedException {
    var program = System.getProperty("quorumkit.paxos.exchange");
    if (program == null) {
      throw new IllegalStateException("No C++ Paxos executable");
    }

    var process =
        new ProcessBuilder(program, turn).directory(directory.toFile()).inheritIO().start();
    assertEquals(0, process.waitFor());
  }
}
