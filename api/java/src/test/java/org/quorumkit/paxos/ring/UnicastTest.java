package org.quorumkit.paxos.ring;

import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.io.IOException;
import java.util.List;
import java.util.Optional;
import java.util.concurrent.Executors;
import java.util.concurrent.atomic.AtomicInteger;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.machine.Transition;
import org.quorumkit.paxos.Step;
import org.quorumkit.paxos.StoppedException;
import org.quorumkit.paxos.Store;
import org.quorumkit.paxos.StoreLease;

@NullMarked
class UnicastTest {
  private static final StateMachine<String, String, String> NAMES =
      StateMachine.returningCustomResult(
          "Moon", Codec.utf8(), (before, name) -> new Transition<>(name, before));

  private static byte[] to(Hop<String, String> hop, int peer) {
    return hop.outgoing().stream()
        .filter(packet -> packet.to() == peer)
        .findFirst()
        .orElseThrow()
        .bytes();
  }

  @Test
  void theThirdSaveStartsTheAnnouncement() throws IOException {
    var group = new Unicast("moon", 5);
    var disk = Store.memory();
    try (var a = group.create(0, Store.memory(), NAMES);
        var c = group.create(2, Store.memory(), NAMES);
        var d = group.create(3, Store.memory(), NAMES);
        var e = group.create(4, Store.memory(), NAMES)) {
      var path = List.of(0, 1, 2, 3, 4);
      byte[] delayed;
      try (var b = group.create(1, disk, NAMES)) {
        var start = a.propose(path, "Steve");
        var left = b.receive(0, to(start, 1));
        var right = c.receive(0, to(start, 2));
        assertTrue(a.receive(2, to(right, 0)).outgoing().isEmpty());
        assertTrue(a.receive(2, to(right, 0)).outgoing().isEmpty());
        assertEquals(2, a.status().promises());

        var first = a.receive(1, to(left, 0));
        assertEquals(List.of(0), first.passed());
        assertTrue(c.receive(0, to(first, 1)).outgoing().isEmpty());
        var next = b.receive(0, to(first, 1));
        assertEquals(List.of(0, 1), next.passed());
        assertFalse(b.status().delivered());
        delayed = to(next, 2);
      }

      try (var b = group.reopen(1, disk, NAMES)) {
        assertEquals(path, b.status().path());
        assertEquals(1, b.status().accepted());
        var repeated = b.receive(0, to(a.retry(), 1));
        assertArrayEquals(delayed, to(repeated, 2));
        assertTrue(c.receive(0, delayed).outgoing().isEmpty());
        var won = c.receive(1, delayed);
        assertEquals(List.of(0, 1, 2), won.passed());
        assertEquals(List.of(new Step.Applied<>(1, "Steve", "Moon")), won.applied());
        assertTrue(c.receive(1, delayed).applied().isEmpty());
        var relay = d.receive(2, to(won, 3));
        assertEquals(0, d.status().accepted());
        var last = e.receive(3, to(relay, 4));
        var learned = a.receive(4, to(last, 0));
        var end = b.receive(0, to(learned, 1));
        assertTrue(end.outgoing().isEmpty());
        assertEquals(won.applied(), end.applied());
        assertEquals("Steve", b.readLocal());
      }
    }
  }

  @Test
  void aRelayStartsAboveTheDecisionItPassedOn() throws IOException {
    var group = new Unicast("moon", 3);
    var disk = Store.memory();
    try (var a = group.create(0, disk, NAMES);
        var b = group.create(1, Store.memory(), NAMES);
        var c = group.create(2, Store.memory(), NAMES)) {
      var prepare = c.propose(List.of(2, 1, 0), "Steve");
      var promise = b.receive(2, to(prepare, 1));
      var vote = c.receive(1, to(promise, 2));
      var decision = b.receive(2, to(vote, 1));

      var before = disk.load().orElseThrow();
      var relay = a.receive(1, to(decision, 0));
      assertEquals(3, relay.ballot());
      assertEquals("Steve", a.readLocal());
      assertEquals(0, a.status().promised());
      assertArrayEquals(before, disk.load().orElseThrow());

      var next = a.propose(List.of(0, 1, 2), "Shirley");
      assertEquals(4, a.status().promised());
      var reply = b.receive(0, to(next, 1));
      var first = a.receive(1, to(reply, 0));
      var again = b.receive(0, to(first, 1));
      assertEquals(4, again.ballot());
      assertTrue(again.applied().isEmpty());
      assertEquals("Steve", b.readLocal());
    }
  }

  // Each opening saves the identity. B next saves the promise, then the vote. Stop at the vote.
  private static final class Cut implements Store {
    private final Store disk = Store.memory();
    private final boolean published;
    private int writes;

    Cut(boolean published) {
      this.published = published;
    }

    @Override
    public Optional<byte[]> load() throws IOException {
      return disk.load();
    }

    @Override
    public void save(byte[] image) throws IOException {
      writes++;
      if (writes != 3 || published) {
        disk.save(image);
      }
      if (writes == 3) {
        throw new IOException("Power cut");
      }
    }
  }

  @Test
  void countSavesEvenWhenTheCallFails() throws IOException {
    var group = new Unicast("moon", 3);
    for (boolean published : List.of(false, true)) {
      var disk = new Cut(published);
      var applications = new AtomicInteger();
      var names =
          StateMachine.returningNewState(
              "Moon",
              Codec.utf8(),
              (before, name) -> {
                applications.incrementAndGet();
                return name;
              });
      try (var a = group.create(0, Store.memory(), names);
          var c = group.create(2, Store.memory(), names)) {
        byte[] first;
        try (var b = group.create(1, disk, names)) {
          var start = a.propose(List.of(0, 1, 2), "Steve");
          var promise = b.receive(0, to(start, 1));
          first = to(a.receive(1, to(promise, 0)), 1);
          assertThrows(IOException.class, () -> b.receive(0, first));
          assertThrows(StoppedException.class, b::status);
          assertEquals(0, applications.get());
        }

        try (var b = group.reopen(1, disk, names)) {
          assertEquals(published ? 1 : 0, b.status().accepted());
          var next = c.propose(List.of(2, 1, 0), "Shirley");
          var reply = b.receive(2, to(next, 1));
          assertTrue(b.receive(0, first).outgoing().isEmpty());
          var second = c.receive(1, to(reply, 2));
          var won = b.receive(2, to(second, 1));
          assertEquals(published ? "Steve" : "Shirley", won.applied().getFirst().result());
          assertEquals(1, applications.get());
        }
      }
    }
  }

  @Test
  void rejectThePathBeforeSpendingTheBallot() throws Exception {
    var group = new Unicast("moon", 3);
    var disk = Store.memory();
    try (var peer = group.create(0, disk, NAMES);
        var worker = Executors.newVirtualThreadPerTaskExecutor()) {
      for (var path : List.of(List.of(0), List.of(1, 0), List.of(0, 1, 1), List.of(0, 3))) {
        assertThrows(IllegalArgumentException.class, () -> peer.propose(path, "Steve"));
      }
      assertThrows(
          IllegalArgumentException.class, () -> peer.propose(List.of(0, 1), "s".repeat(1025)));
      assertThrows(IllegalStateException.class, () -> group.reopen(0, disk, NAMES));
      assertThrows(IllegalStateException.class, () -> group.create(0, disk, NAMES));
      worker.submit(() -> assertThrows(IllegalStateException.class, peer::retry)).get();
      assertEquals(0, peer.status().promised());
      assertEquals(1, peer.propose(List.of(0, 1), "").outgoing().size());
      assertEquals(1, peer.status().promised());
    }
    assertThrows(IllegalStateException.class, () -> group.reopen(1, disk, NAMES));
    assertThrows(IllegalStateException.class, () -> group.reopen(0, Store.memory(), NAMES));
  }

  @Test
  void aSecondCloseCannotReleaseSomebodyElsesLease() throws IOException {
    var disk = Store.memory();
    var group = new Unicast("moon", 1);
    var lease = new StoreLease(disk);
    lease.close();
    try (var peer = group.create(0, disk, NAMES)) {
      lease.close();
      assertThrows(IllegalStateException.class, () -> group.reopen(0, disk, NAMES));
      assertEquals("Moon", peer.propose(List.of(0), "Steve").applied().getFirst().result());
      assertTrue(peer.retry().applied().isEmpty());
    }
  }
}
