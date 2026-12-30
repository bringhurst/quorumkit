package org.quorumkit.paxos;

import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.List;
import java.util.Optional;
import java.util.concurrent.Executors;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.machine.Transition;

@NullMarked
class ReplicaTest {
  private static final StateMachine<String, String, String> NAMES =
      StateMachine.returningCustomResult(
          "Gale", Codec.utf8(), (before, name) -> new Transition<>(name, before));

  private static byte[] to(Step<String, String> step, int destination) {
    return step.outgoing().stream()
        .filter(packet -> packet.to() == destination)
        .findFirst()
        .orElseThrow()
        .bytes();
  }

  @Test
  void recoverAChoiceBeforeTheCallerGetsAReceipt() throws IOException {
    var group = Paxos.majority("drawing", 3);
    var disk = Journal.memory();
    try (var second = group.create(1, Journal.memory(), NAMES);
        var third = group.create(2, Journal.memory(), NAMES)) {
      byte[] delayed;
      try (var first = group.create(0, disk, NAMES)) {
        assertThrows(IllegalStateException.class, () -> first.submit("Steve"));
        var promise = second.receive(0, to(first.prepare(), 1));
        first.receive(1, to(promise, 0));
        var command = first.submit("Steve");
        assertEquals(1, command.submittedSlot());
        assertTrue(command.applied().isEmpty());
        delayed = to(second.receive(0, to(command, 1)), 0);
      }

      var promise = second.receive(2, to(third.prepare(), 1));
      var recovered = third.receive(1, to(promise, 2));
      var votes = second.receive(2, to(recovered, 1));
      var result = third.receive(1, to(votes, 2));
      assertEquals(List.of(new Step.Applied<>(1, "Steve", "Gale")), result.applied());
      assertEquals("Steve", third.readLocal());

      try (var back = group.reopen(0, disk, NAMES)) {
        assertTrue(back.receive(1, delayed).applied().isEmpty());
        assertEquals("Gale", back.readLocal());
        assertEquals(result.applied(), back.receive(2, to(third.retry(), 0)).applied());
        assertTrue(back.receive(2, to(result, 0)).applied().isEmpty());
        assertEquals("Steve", back.readLocal());
      }
    }
  }

  @Test
  void rejectLongNamesAndCommandsBeforeAssigningASlot() throws IOException {
    assertThrows(IllegalArgumentException.class, () -> Paxos.majority("羽".repeat(86), 1));
    var group = Paxos.majority("羽".repeat(85), 1);
    try (var peer = group.create(0, Journal.memory(), NAMES)) {
      peer.prepare();
      var limit = "s".repeat(Paxos.MAX_COMMAND_BYTES);
      assertThrows(IllegalArgumentException.class, () -> peer.submit(limit + "!"));
      assertEquals(1, peer.submit(limit).submittedSlot());
      assertEquals(limit, peer.readLocal());
    }
  }

  @Test
  void oneMoreCommandNeedsAnotherBatch() throws IOException {
    var group = Paxos.majority("long", 3);
    try (var first = group.create(0, Journal.memory(), NAMES);
        var second = group.create(1, Journal.memory(), NAMES);
        var third = group.create(2, Journal.memory(), NAMES)) {
      var promise = second.receive(0, to(first.prepare(), 1));
      first.receive(1, to(promise, 0));
      for (int i = 0; i < 256; i++) {
        first.submit("Shirley");
      }
      var tail = first.submit("Steve");
      second.receive(0, to(tail, 1));

      var report = second.receive(2, to(third.prepare(), 1));
      var page = third.receive(1, to(report, 2));
      assertTrue(page.more());
      assertEquals(512, page.outgoing().size());
      var last = third.retry();
      assertEquals(2, last.outgoing().size());
      assertFalse(last.more());

      // The first 256 slots are holes. Choose the final command first.
      var ack = second.receive(2, to(last, 1));
      assertTrue(third.receive(1, to(ack, 2)).applied().isEmpty());
      for (var packet : page.outgoing()) {
        if (packet.to() == 1) {
          var vote = second.receive(2, packet.bytes());
          third.receive(1, to(vote, 2));
        }
      }
      assertEquals(257, third.status().delivered());
      assertEquals("Steve", third.readLocal());
    }
  }

  @Test
  void retryAfterTheLargestPageOfVotes() throws IOException {
    var name = "g".repeat(255);
    retryPage(Paxos.majority(name, 3));
    var pairs = List.of(3L, 5L, 6L);
    retryPage(new VotingSets(name, 3, pairs, pairs));
  }

  private static void retryPage(PaxosGroup policy) throws IOException {
    var group = policy.withCheckpoints("f".repeat(255));
    var names = NAMES.snapshotsWith("f".repeat(255), Codec.utf8());
    try (var a = group.create(0, Journal.memory(), names);
        var b = group.create(1, Journal.memory(), names);
        var c = group.create(2, Journal.memory(), names)) {
      var promise = b.receive(0, to(a.prepare(), 1));
      a.receive(1, to(promise, 0));
      var vote = b.receive(0, to(a.submit("Gale"), 1));
      b.receive(0, to(a.receive(1, to(vote, 0)), 1));
      assertEquals(1, b.saveCheckpoint());

      var command = "x".repeat(Paxos.MAX_COMMAND_BYTES);
      for (int i = 0; i < 256; ++i) {
        b.receive(0, to(a.submit(command), 1));
      }
      b.receive(0, to(a.submit("Alice"), 1));

      var first = to(b.receive(2, to(c.prepare(), 1)), 2);
      assertEquals(group.packetLimit(), first.length);
      var request = to(c.receive(1, first), 1);
      assertEquals(Status.Phase.PREPARING, c.status().phase());
      assertArrayEquals(request, to(c.retry(), 1));

      var last = b.receive(2, request);
      var fetch = c.receive(1, to(last, 2));
      var copy = b.receive(2, to(fetch, 1));
      assertTrue(c.receive(1, to(copy, 2)).more());
      assertEquals(1, c.status().cut());
      assertEquals(259, c.submit("Bob").submittedSlot());
    }
  }

  @Test
  void fourPromisesLetTwoOfFiveChooseMoreCommands() throws IOException {
    assertThrows(IllegalArgumentException.class, () -> new Paxos("file", 5, 3, 2));
    var group = new Paxos("file", 5, 4, 2);
    try (var a = group.create(0, Journal.memory(), NAMES);
        var b = group.create(1, Journal.memory(), NAMES);
        var c = group.create(2, Journal.memory(), NAMES);
        var d = group.create(3, Journal.memory(), NAMES)) {
      var prepare = a.prepare();
      var promise = to(b.receive(0, to(prepare, 1)), 0);
      a.receive(1, promise);
      a.receive(1, promise);
      a.receive(3, promise);
      a.receive(2, to(c.receive(0, to(prepare, 2)), 0));
      assertEquals(Status.Phase.PREPARING, a.status().phase());
      a.receive(3, to(d.receive(0, to(prepare, 3)), 0));

      var first = a.submit("Shirley");
      var second = a.submit("");
      var early = b.receive(0, to(second, 1));
      assertTrue(a.receive(1, to(early, 0)).applied().isEmpty());
      var late = b.receive(0, to(first, 1));
      assertEquals(
          List.of(new Step.Applied<>(1, "Shirley", "Gale"), new Step.Applied<>(2, "", "Shirley")),
          a.receive(1, to(late, 0)).applied());
      assertEquals(2, a.status().delivered());
    }
  }

  @Test
  void onlyOneReplicaCanSpendTheNextBallot() throws IOException {
    var group = Paxos.majority("file", 1);
    var disk = Journal.memory();
    try (var peer = group.create(0, disk, NAMES)) {
      assertThrows(IllegalStateException.class, () -> group.reopen(0, disk, NAMES));
      peer.prepare();
      assertThrows(IllegalStateException.class, () -> group.reopen(0, disk, NAMES));
    }

    try (var next = group.reopen(0, disk, NAMES)) {
      next.prepare();
      assertEquals(2, next.status().ballot());
    }
  }

  @Test
  void reopenTheDiskAndCheckItsOwner(@TempDir Path directory) throws IOException {
    var path = directory.resolve("peer");
    var disk = Journal.directory(path);
    var group = Paxos.majority("file", 1);
    assertThrows(IOException.class, () -> group.reopen(0, disk, NAMES));
    assertFalse(Files.exists(path));

    Files.createDirectory(path);
    var head = path.resolve("current");
    assertThrows(IllegalStateException.class, () -> group.reopen(0, disk, NAMES));
    assertFalse(Files.exists(head));

    try (var first = group.create(0, disk, NAMES)) {
      first.prepare();
      var alias = Journal.directory(directory.resolve(".").resolve("peer"));
      assertThrows(IOException.class, () -> group.reopen(0, alias, NAMES));
      first.submit("Steve");
      first.submit("Shirley");
    }

    var image = Files.readAllBytes(head);
    var other = Paxos.majority("fees", 1);
    assertThrows(IllegalStateException.class, () -> other.reopen(0, disk, NAMES));
    assertThrows(IllegalStateException.class, () -> group.create(0, disk, NAMES));
    assertArrayEquals(image, Files.readAllBytes(head));

    try (var recovered = group.reopen(0, disk, NAMES)) {
      assertEquals(1, recovered.status().promised());
      assertEquals(2, recovered.prepare().applied().size());
      assertEquals("Shirley", recovered.readLocal());
      assertEquals(2, recovered.status().ballot());
    }

    Files.write(head, new byte[0]);
    assertThrows(IllegalStateException.class, () -> group.reopen(0, disk, NAMES));

    Files.delete(head);
    assertThrows(IOException.class, () -> group.reopen(0, disk, NAMES));
    assertThrows(IOException.class, () -> group.create(0, disk, NAMES));
  }

  @Test
  void failedWriteStopsThePeerOnEitherSideOfPublication() throws IOException {
    var group = Paxos.majority("file", 1);
    for (boolean after : List.of(false, true)) {
      var disk = Journal.memory();
      var failing =
          new Journal.Storage() {
            private boolean cutPower;

            @Override
            public Optional<Journal.Contents> load() throws IOException {
              return disk.load();
            }

            @Override
            public void save(Journal.Cursor next, byte[] data) throws IOException {
              if (!cutPower || after) {
                disk.save(next, data);
              }

              if (cutPower) {
                throw new IOException("Power cut");
              }
            }
          };

      try (var peer = group.create(0, failing, NAMES)) {
        peer.prepare();
        failing.cutPower = true;
        assertThrows(IOException.class, () -> peer.submit("Steve"));
        assertThrows(StoppedException.class, peer::retry);
        assertThrows(StoppedException.class, peer::status);
      }
      failing.cutPower = false;
      try (var back = group.reopen(0, failing, NAMES)) {
        back.prepare();
        assertEquals(after ? "Steve" : "Gale", back.readLocal());
      }
    }
  }

  @Test
  void aForeignThreadCannotCloseTheHandle() throws Exception {
    try (var peer = Paxos.majority("file", 1).create(0, Journal.memory(), NAMES);
        var executor = Executors.newVirtualThreadPerTaskExecutor()) {
      executor.submit(() -> assertThrows(IllegalStateException.class, peer::close)).get();
      peer.prepare();
      assertEquals(Status.Phase.LEADER, peer.status().phase());
    }
  }
}
