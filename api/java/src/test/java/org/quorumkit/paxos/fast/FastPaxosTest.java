package org.quorumkit.paxos.fast;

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
import org.quorumkit.paxos.ring.Unicast;

@NullMarked
class FastPaxosTest {
  private static final FastPaxos COVER = new FastPaxos("book", 5, 3, 3, 4);
  private static final StateMachine<String, String, String> NAMES =
      StateMachine.returningCustomResult(
          "Gale", Codec.utf8(), (before, name) -> new Transition<>(name, before));

  private static byte[] to(Step<String, String> step, int peer) {
    return step.outgoing().stream().filter(p -> p.to() == peer).findFirst().orElseThrow().bytes();
  }

  private static Step<String, String> prepare(
      Replica<String, String, String> a,
      Replica<String, String, String> b,
      Replica<String, String, String> c,
      Step<String, String> start)
      throws IOException {
    var one = to(b.receive(0, to(start, 1)), 0);
    var two = to(c.receive(0, to(start, 2)), 0);
    assertTrue(a.receive(1, one).outgoing().isEmpty());
    assertTrue(a.receive(1, one).outgoing().isEmpty());
    return a.receive(2, two);
  }

  @Test
  void bLearnsTheNameItVotedAgainst() throws IOException {
    try (var a = COVER.create(0, Store.memory(), NAMES);
        var b = COVER.create(1, Store.memory(), NAMES);
        var c = COVER.create(2, Store.memory(), NAMES);
        var d = COVER.create(3, Store.memory(), NAMES);
        var e = COVER.create(4, Store.memory(), NAMES)) {
      var invite = prepare(a, b, c, a.openFast());
      assertEquals(1, a.status().open());
      assertTrue(e.propose(1, "Steve").outgoing().isEmpty());
      e.receive(1, to(invite, 4));
      assertEquals(0, e.status().open());

      b.receive(0, to(invite, 1));
      c.receive(0, to(invite, 2));
      d.receive(0, to(invite, 3));
      e.receive(0, to(a.retry(), 4));
      assertEquals(1, e.status().open());
      var first = b.propose(1, "Shirley");
      assertTrue(b.propose(1, "Steve").outgoing().isEmpty());
      assertArrayEquals(to(first, 0), to(b.retry(), 0));

      b.receive(0, to(a.propose(1, "Steve"), 1));
      b.receive(2, to(c.propose(1, "Steve"), 1));
      var third = to(d.propose(1, "Steve"), 1);
      b.receive(3, third);
      assertTrue(b.receive(3, third).applied().isEmpty());
      assertEquals("Gale", b.readLocal());

      var last = to(e.propose(1, "Steve"), 1);
      var result = b.receive(4, last);
      assertEquals(List.of(new Step.Applied<>(1, "Steve", "Gale")), result.applied());
      assertEquals("Steve", b.readLocal());
      assertTrue(b.status().delivered());
      assertTrue(b.receive(4, last).applied().isEmpty());
    }
  }

  @Test
  void cNeverVotedSoTheClassicRoundCanChooseAnEmptyCommand() throws IOException {
    try (var a = COVER.create(0, Store.memory(), NAMES);
        var b = COVER.create(1, Store.memory(), NAMES);
        var c = COVER.create(2, Store.memory(), NAMES)) {
      var first = a.openFast();
      var late = b.receive(0, to(first, 1));
      var retry = a.retry();
      assertEquals(11, a.status().preparing());
      assertTrue(a.receive(1, to(late, 0)).outgoing().isEmpty());
      var invite = prepare(a, b, c, retry);
      b.receive(0, to(invite, 1));
      a.propose(11, "Steve");
      b.propose(11, "Shirley");

      var fixed = prepare(a, b, c, a.recover(""));
      assertEquals(12, a.status().accepted());
      assertEquals(0, a.status().open());
      var left = b.receive(0, to(fixed, 1));
      var right = c.receive(0, to(fixed, 2));
      assertTrue(a.receive(1, to(left, 0)).applied().isEmpty());
      var result = a.receive(2, to(right, 0));
      assertEquals("", result.applied().getFirst().command());
      assertEquals(0, result.submittedSlot());
      assertTrue(b.propose(11, "Steve").outgoing().isEmpty());
    }
  }

  // The first save creates the disk. The second leaves the invitation
  // open. The third might already contain the winner when power fails.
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
  void javaMustSaveBeforeApplyingTheDecision() throws IOException {
    var group = new FastPaxos("book", 1, 1, 1, 1);
    for (boolean published : List.of(false, true)) {
      var disk = new Cut(published);
      var applications = new AtomicInteger();
      var machine =
          StateMachine.returningNewState(
              "Gale",
              Codec.utf8(),
              (before, name) -> {
                applications.incrementAndGet();
                return name;
              });
      try (var a = group.create(0, disk, machine)) {
        a.openFast();
        assertThrows(IOException.class, () -> a.propose(1, "Steve"));
        assertThrows(StoppedException.class, a::retry);
        assertEquals(0, applications.get());
      }

      try (var a = group.reopen(0, disk, machine)) {
        assertEquals(0, a.status().open());
        assertEquals(published ? 1 : 0, a.status().accepted());
        var decision = a.recover("Shirley");
        assertEquals(published ? "Steve" : "Shirley", decision.applied().getFirst().result());
        assertEquals(1, applications.get());
      }
    }
  }

  @Test
  void rejectUnsafeCountsBeforeOpeningADisk() throws Exception {
    assertThrows(IllegalArgumentException.class, () -> new FastPaxos("book", 5, 3, 3, 3));
    assertThrows(IllegalArgumentException.class, () -> new FastPaxos("book", 5, 3, 2, 4));
    assertThrows(
        IllegalArgumentException.class, () -> new FastPaxos("book", 5, 3, 3, Integer.MAX_VALUE));
    assertThrows(IllegalArgumentException.class, () -> new FastPaxos("鵝".repeat(86), 5, 3, 3, 4));
    assertThrows(IllegalArgumentException.class, () -> new FastPaxos("book", 65, 65, 1, 64));
    assertThrows(IllegalArgumentException.class, () -> COVER.create(5, Store.memory(), NAMES));

    var disk = Store.memory();
    var group = new FastPaxos("鵝".repeat(85), 64, 64, 1, 33);
    try (var a = group.create(63, disk, NAMES);
        var worker = Executors.newVirtualThreadPerTaskExecutor()) {
      worker.submit(() -> assertThrows(IllegalStateException.class, a::openFast)).get();
      assertThrows(
          IllegalStateException.class, () -> new Unicast("book", 5).reopen(0, disk, NAMES));
      assertThrows(IllegalStateException.class, () -> group.create(63, disk, NAMES));
      assertThrows(IllegalArgumentException.class, () -> a.propose(127, "x".repeat(1025)));
      assertThrows(IllegalArgumentException.class, () -> a.recover("x".repeat(1025)));
      assertEquals(0, a.status().promised());
      assertTrue(a.receive(0, new byte[2049]).outgoing().isEmpty());
      assertEquals(63, a.openFast().outgoing().size());
      assertEquals(127, a.status().preparing());
    }

    assertThrows(IllegalStateException.class, () -> group.reopen(62, disk, NAMES));
    var other = new FastPaxos(group.group(), 64, 64, 1, 34);
    assertThrows(IllegalStateException.class, () -> other.reopen(63, disk, NAMES));
    try (var voter = group.reopen(63, disk, NAMES)) {
      assertEquals(127, voter.status().promised());
      assertFalse(voter.status().delivered());
    }
  }
}
