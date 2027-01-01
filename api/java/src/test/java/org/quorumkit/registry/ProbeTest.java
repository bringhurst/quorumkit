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
import java.util.Optional;
import java.util.OptionalLong;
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
import org.quorumkit.raft.SnapshotPolicy;
import org.quorumkit.raft.SnapshotPool;
import org.quorumkit.raft.SnapshotSchedule;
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

  private record Pause(
      ProbeNetwork.Traffic atFour, ProbeNetwork.Traffic atWake, long falseAlarms, long cleared) {}

  // A misses its alarm at 3 while C answers B normally. The fee book
  // gets its own owner event at 4 on this same virtual timeline.
  private static Pause pausedObserver(boolean save) throws InterruptedException {
    var clock = new ProbeClock(new SimulatedNetwork());
    var plan = Simulation.group("fees").voters("a").seed(42);
    var book =
        StateMachine.returningNewState(0L, Codec.int64(), Long::sum)
            .snapshotsWith("sum/1", Codec.int64());
    var policy =
        new SnapshotPolicy(
            OptionalLong.empty(), OptionalLong.empty(), Optional.of(Duration.ofMillis(4)), 3);
    var request =
        new SnapshotPool.Request(
            policy,
            SnapshotPolicy.Check.ROUTINE,
            8,
            256,
            4096,
            4096,
            0,
            OptionalLong.of(1 << 20),
            Optional.empty());
    var warnings = new ArrayList<Hint>();
    try (var pool = new SnapshotPool(1, 1 << 20, 1 << 20, 4096, Optional.empty());
        var group = plan.openOn(clock.network(), book);
        var probes = new ProbeNetwork(clock, List.of(A, B, C), warnings::add)) {
      var leader = group.awaitLeader();
      var fee = leader.submitWithPosition(7L).position();
      long start = clock.now();
      if (save) {
        leader.scheduleSnapshots(pool, request, Duration.ofSeconds(1));
      }

      probes.probe(A, C);
      probes.probe(B, C);
      probes.pause(A, 15);
      clock.advance(4);
      var atFour = probes.traffic();
      assertEquals(1, probes.results().size());
      assertEquals(Outcome.DIRECT, probes.results().getFirst().outcome());
      assertEquals(start + 2, probes.results().getFirst().observedAt());
      if (save) {
        assertEquals(SnapshotSchedule.State.IDLE, leader.snapshotSchedule().state());
        assertEquals(start + 4, leader.latestSnapshotSave().orElseThrow().ownerMillis());
        assertEquals(fee.index(), leader.status().snapshotIndex());
      } else {
        assertTrue(leader.latestSnapshotSave().isEmpty());
      }

      clock.advance(11);
      var atWake = probes.traffic();
      assertEquals(Outcome.MISSED, probes.results().getLast().outcome());
      assertEquals(start + 15, probes.results().getLast().observedAt());
      assertEquals(Health.SUSPECT, probes.view(AC).report().state());
      long alarms = warnings.stream().filter(Hint::suspect).count();

      // The warning has no authority over the fee book or its quorum.
      probes.probe(A, C);
      clock.advance(2);
      assertEquals(Health.ALIVE, probes.view(AC).report().state());
      assertEquals(7L, leader.readWithQuorum());
      return new Pause(atFour, atWake, alarms, probes.view(AC).observedAt() - start);
    }
  }

  @Test
  void compareTheSamePauseDuringASnapshot() throws InterruptedException {
    var quiet = pausedObserver(/* save= */ false);
    assertEquals(quiet, pausedObserver(/* save= */ true));
    // Two direct pings and two replies, each with one 17-byte report.
    assertEquals(new ProbeNetwork.Traffic(1, 2, 4, 288, 0), quiet.atFour());
    assertEquals(new ProbeNetwork.Traffic(0, 2, 4, 288, 12), quiet.atWake());
    assertEquals(1, quiet.falseAlarms());
    assertEquals(17, quiet.cleared());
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
