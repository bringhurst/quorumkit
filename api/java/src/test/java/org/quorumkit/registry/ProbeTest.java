package org.quorumkit.registry;

import static org.junit.jupiter.api.Assertions.assertDoesNotThrow;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;
import static org.quorumkit.registry.ProbeLinks.Desk.A;
import static org.quorumkit.registry.ProbeLinks.Desk.B;
import static org.quorumkit.registry.ProbeLinks.Desk.C;
import static org.quorumkit.registry.ProbeLinks.Desk.D;
import static org.quorumkit.registry.ProbeLinks.Desk.E;

import java.time.Duration;
import java.util.ArrayList;
import java.util.List;
import java.util.Set;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.condition.EnabledIfSystemProperty;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.raft.ProbeClock;
import org.quorumkit.raft.Replica;
import org.quorumkit.raft.SimulatedNetwork;
import org.quorumkit.raft.Simulation;
import org.quorumkit.registry.ProbeLinks.Desk;
import org.quorumkit.registry.ProbeLinks.Hint;
import org.quorumkit.registry.ProbeLinks.Link;
import org.quorumkit.swim.Report.Health;
import org.quorumkit.swim.Step.Outcome;

/// Four desks keep pinging C while its detector sleeps. Can C's voter still print Alice's receipt?
/// Compare the Raft deliveries, disk restart and receipt with a day without probes.
@NullMarked
@EnabledIfSystemProperty(named = "quorumkit.swim", matches = "true")
final class ProbeTest {
  private static final List<Desk> DESKS = List.of(A, B, C, D, E);
  private static final Link AC = new Link(A, C);

  @Test
  void bCanGetThroughToC() {
    var clock = new ProbeClock(new SimulatedNetwork());
    var links = new ProbeLinks(clock);
    try (var probes = new ProbeNetwork(clock, DESKS, links::observe)) {
      probes.cut(Set.of(AC));
      probes.probe(A, C, B);
      clock.advance(6);
      assertTrue(probes.results().isEmpty());

      clock.advance(1);
      assertEquals(1, probes.results().size());
      var result = probes.results().getFirst();
      assertEquals(Outcome.RELAYED, result.outcome());
      assertEquals(12, result.via().orElseThrow());
      assertEquals(7, result.observedAt());

      clock.advance(3);
      probes.probe(C, A);
      clock.advance(10);
      assertEquals(Outcome.MISSED, probes.results().getLast().outcome());
      assertEquals(Health.ALIVE, probes.view(AC).report().state());
      assertEquals(Health.SUSPECT, probes.view(new Link(C, A)).report().state());

      // A's ACK gets lost. The next two pings carry A's refutation through B to C.
      var arrived = new ArrayList<String>();
      links.send(C, A, () -> arrived.add(clock.now() + " at A"));
      links.send(A, C, () -> arrived.add(clock.now() + " at C"));
      probes.probe(C, A);
      clock.advance(1);
      probes.probe(A, B);
      clock.advance(1);
      probes.probe(B, C);
      clock.advance(1);
      var news = probes.view(new Link(C, A));
      assertEquals(Health.ALIVE, news.report().state());
      assertEquals(1, news.report().incarnation());
      assertEquals(23, news.observedAt());

      // C's miss for incarnation zero cannot put the old suspicion back.
      clock.advance(7);
      var miss = probes.results().getLast();
      assertEquals(Outcome.MISSED, miss.outcome());
      assertEquals(30, miss.observedAt());
      assertEquals(0, miss.incarnation());
      assertEquals(news, probes.view(new Link(C, A)));
      assertEquals(List.of("21 at C", "26 at A"), arrived);
    }
  }

  @Test
  void anOldSuspicionArrivesAfterTwoRefutations() {
    var clock = new ProbeClock(new SimulatedNetwork());
    var links = new ProbeLinks(clock);
    var news = new ArrayList<Hint>();
    try (var probes = new ProbeNetwork(clock, List.of(A, C), news::add)) {
      for (int i = 1; i <= 2; i++) {
        probes.cut(Set.of(AC));
        probes.probe(A, C);
        clock.advance(10);
        var suspicion = news.getLast();
        assertTrue(suspicion.suspect());

        probes.cut(Set.of());
        probes.probe(A, C);
        clock.advance(10);
        var reply = probes.view(AC);
        assertEquals(Health.ALIVE, reply.report().state());
        assertEquals(i, reply.report().incarnation());
        links.observe(news.getLast());
      }

      news.stream().filter(Hint::suspect).forEach(links::observe);
      links.observe(new Hint(AC, clock.now() + 1, /* suspect= */ true));

      var arrived = new ArrayList<Long>();
      links.send(A, C, () -> arrived.add(clock.now()));
      clock.advance(100);
      assertEquals(List.of(41L), arrived);
      assertEquals(Health.ALIVE, probes.view(AC).report().state());
      assertEquals(4, probes.results().size());
    }
  }

  private record History(List<String> packets, long receiptAt, long finished) {}

  private static History print(Simulation<Long, Long, Long> group, Replica<Long, Long, Long> leader)
      throws InterruptedException {
    var receipt = leader.submitWithPosition(1L);
    long receiptAt = group.nowMillis();
    assertEquals(1L, receipt.result());
    assertEquals("receipts", receipt.position().group());
    assertEquals(1, receipt.position().term());
    assertEquals(2, receipt.position().index());

    var printer = group.peer("c");
    var wait = Duration.ofSeconds(2);
    assertEquals(1L, printer.readAtLeast(receipt.position(), wait));
    group.crash(printer);
    assertEquals(1L, group.restart("c").readAtLeast(receipt.position(), wait));
    assertEquals(1L, group.awaitLeader().readWithQuorum());

    return new History(group.trace(), receiptAt, group.nowMillis());
  }

  private static History shift(boolean flood) throws InterruptedException {
    var clock = new ProbeClock(new SimulatedNetwork());
    var plan = Simulation.group("receipts").voters("a", "b", "c").seed(42);
    var count = StateMachine.returningNewState(0L, Codec.int64(), Long::sum);
    var links = new ProbeLinks(clock);

    try (var group = plan.openOn(clock.network(), count)) {
      var leader = group.awaitLeader();
      if (!flood) {
        clock.advance(40);
        return print(group, leader);
      }

      try (var probes = new ProbeNetwork(clock, DESKS, links::observe)) {
        probes.pause(C, 50);
        for (int i = 0; i < 5; i++) {
          for (var from : List.of(A, B, D, E)) {
            probes.probe(from, C);
          }

          if (i < 4) {
            clock.advance(10);
          }
        }

        // The fifth round finds all sixteen slots in use. The voter still has its own queue.
        assertEquals(4, probes.full());
        assertEquals(0, probes.throttled());

        var history = print(group, leader);
        assertEquals(12, probes.throttled());
        assertEquals(20, probes.results().size());
        probes.results().forEach(result -> assertEquals(Outcome.MISSED, result.outcome()));
        assertEquals(Health.DEAD, probes.view(AC).report().state());

        return history;
      }
    }
  }

  @Test
  void aFullProbeQueueCannotDelayTheReceipt() throws InterruptedException {
    var quiet = shift(/* flood= */ false);
    assertEquals(quiet, shift(/* flood= */ true));
    assertTrue(quiet.packets().contains("542 leader a term 1"));
    assertEquals(598, quiet.receiptAt());
    assertTrue(quiet.packets().contains("641 crash c"));
    assertTrue(quiet.packets().contains("641 open c"));
    assertEquals(756, quiet.finished());
  }

  @Test
  void closingTheDetectorLeavesTheDataLinkOpen() {
    var clock = new ProbeClock(new SimulatedNetwork());
    var links = new ProbeLinks(clock);
    var news = new ArrayList<Hint>();
    var packets = new ArrayList<Long>();
    try (var probes = new ProbeNetwork(clock, List.of(A, C), news::add)) {
      assertThrows(IllegalArgumentException.class, () -> probes.probe(B, C));
      assertThrows(IllegalArgumentException.class, () -> probes.probe(A, B));

      // A cancels its timer on the ACK. Pausing C replaces its timer with a later one.
      probes.probe(A, C);
      clock.advance(2);
      assertEquals(1, probes.results().size());

      probes.probe(C, A);
      probes.pause(C, 20);
      links.send(A, C, () -> packets.add(clock.now()));
    }

    assertDoesNotThrow(() -> clock.advance(100));
    assertEquals(List.of(3L), packets);
    assertEquals(2, news.size());
  }
}
