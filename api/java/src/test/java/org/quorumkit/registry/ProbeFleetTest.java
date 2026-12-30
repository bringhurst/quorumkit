package org.quorumkit.registry;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertInstanceOf;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;
import static org.quorumkit.registry.ProbeLinks.Desk.A;
import static org.quorumkit.registry.ProbeLinks.Desk.B;
import static org.quorumkit.registry.ProbeLinks.Desk.C;
import static org.quorumkit.registry.ProbeLinks.Desk.D;
import static org.quorumkit.registry.ProbeLinks.Desk.E;

import java.nio.file.Path;
import java.time.Duration;
import java.util.List;
import java.util.Map;
import java.util.Set;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.AfterEach;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.Timeout;
import org.junit.jupiter.api.condition.EnabledIfSystemProperty;
import org.junit.jupiter.api.io.TempDir;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.raft.CommitPosition;
import org.quorumkit.raft.Membership;
import org.quorumkit.raft.ProbeClock;
import org.quorumkit.raft.RequestTimeoutException;
import org.quorumkit.raft.SimulatedNetwork;
import org.quorumkit.raft.Simulation;
import org.quorumkit.registry.Placement.Host;
import org.quorumkit.registry.Placement.Report;
import org.quorumkit.registry.Placement.Wait;
import org.quorumkit.registry.ProbeLinks.Desk;
import org.quorumkit.registry.ProbeLinks.Link;
import org.quorumkit.registry.RaftFleet.Plan;
import org.quorumkit.registry.RaftFleet.Route;
import org.quorumkit.registry.SpareSlots.Blocked;
import org.quorumkit.registry.SpareSlots.Conditions;
import org.quorumkit.registry.SpareSlots.Spare;
import org.quorumkit.registry.VoterMove.Outcome;
import org.quorumkit.registry.VoterMove.Stage;
import org.quorumkit.swim.Report.Health;
import org.quorumkit.swim.Swim;

/// C loses power. Can D take all three votes? D already votes in inventory. E needs a second
/// printer. Follow the ledger through both changes on the same clock as the probes.
@NullMarked
@Timeout(30)
@EnabledIfSystemProperty(named = "quorumkit.swim", matches = "true")
final class ProbeFleetTest {
  private static final Duration WAIT = Duration.ofSeconds(6);
  private static final Swim WATCH = new Swim(3, 6000, 90_000, 16, 4);
  private static final List<Desk> DESKS = List.of(A, B, C, D, E);
  private static final Link AC = new Link(A, C);
  private static final Link BC = new Link(B, C);
  private static final Map<Long, String> NODES =
      Map.of(31L, "a", 12L, "b", 47L, "c", 94L, "d", 39L, "e");
  private static final List<Host> HOSTS =
      List.of(
          new Host("a", "west", 0),
          new Host("b", "north", 0),
          new Host("c", "east", 0),
          new Host("d", "east", 1),
          new Host("e", "north", 0));
  private static final Set<String> WITHOUT_C = Set.of("a", "b", "d", "e");
  private static final StateMachine<Long, Long, Long> COUNT =
      StateMachine.returningNewState(0L, Codec.int64(), Long::sum)
          .snapshotsWith("sum/1", Codec.int64());

  private final ProbeClock clock = new ProbeClock(new SimulatedNetwork());
  private final ProbeLog log = new ProbeLog(NODES);
  private final Simulation<String, String, String> ledger =
      Simulation.group("ledger")
          .voters("1", "2", "3")
          .seed(42)
          .openOn(
              clock.network(),
              StateMachine.returningNewState("Dave", Codec.utf8(), (old, name) -> name));
  private final Simulation<Long, Long, Long> stock =
      Simulation.group("inventory").voters("1", "2", "3").seed(7).openOn(clock.network(), COUNT);
  private final Simulation<Long, Long, Long> printer =
      Simulation.group("receipts").voters("p", "q", "r").seed(21).openOn(clock.network(), COUNT);
  private final RaftFleet fleet =
      new RaftFleet(
          HOSTS,
          List.of(
              new Route("ledger", Map.of("a", "1", "b", "2", "c", "3"), ledger::awaitLeader),
              new Route("inventory", Map.of("b", "1", "c", "2", "d", "3"), stock::awaitLeader),
              new Route("receipts", Map.of("a", "p", "c", "q", "e", "r"), printer::awaitLeader)),
          clock::now);
  private final SpareSlots slots = new SpareSlots(fleet, List.of(new Spare("ledger", "d", "4")));

  @AfterEach
  void close() {
    printer.close();
    stock.close();
    ledger.close();
  }

  private Conditions conditions() {
    return new Conditions(WITHOUT_C, log.snapshot(clock.now()));
  }

  // Leave the reverse links open. Probes start nine seconds apart and expire six seconds later.
  private void watch(ProbeNetwork probes) {
    probes.cut(Set.of(AC, BC));

    for (int round = 0; round < 7; round++) {
      clock.schedule(
          clock.now() + round * 9000,
          () -> {
            probes.probe(A, C);
            probes.probe(B, C);
          });
    }
  }

  @SuppressWarnings("SystemOut") // The power cut guide shows this trace with Gradle's --info.
  private void trace(String event) {
    IO.println(clock.now() + " ms: " + event);
  }

  @Test
  void onePowerCutStopsThreeVoters(@TempDir Path home) throws Exception {
    // A's printer was already down. C loses all three voters at once.
    printer.crash(printer.peer("p"));

    ledger.crash(ledger.peer("3"));
    printer.crash(printer.peer("q"));
    stock.crash(stock.peer("2"));

    try (var probes = new ProbeNetwork(clock, DESKS, WATCH, log::observe)) {
      watch(probes);

      var name = ledger.awaitLeader().submit("Steve");
      assertEquals("Steve", name);
      trace("ledger: " + name);

      var count = stock.awaitLeader().submitWithPosition(7L);
      assertEquals(7L, count.result());
      trace("inventory: " + count.result());

      var plan = inspectOutage(probes);
      var removal = moveLedger(home, plan);
      var copy = ledger.peer("4").readAtLeast(removal, WAIT);
      assertEquals("Steve", copy);
      trace("ledger on D: " + copy);

      assertThrows(
          IllegalArgumentException.class, () -> stock.peer("3").readAtLeast(removal, WAIT));
      assertEquals(List.of("1", "2", "4"), ledger.awaitLeader().status().voters());
      assertEquals(List.of("1", "2", "3"), stock.awaitLeader().status().voters());
      assertThrows(RequestTimeoutException.class, () -> printer.awaitLeader(WAIT));

      // Reopen C's other disks. The old stock count must catch up. E now has a partner.
      assertThrows(IllegalArgumentException.class, () -> stock.startLearner("2"));
      var inventory = stock.restart("2");
      assertEquals(0L, inventory.readLocal());

      var restored = inventory.readAtLeast(count.position(), WAIT);
      assertEquals(7L, restored);
      trace("inventory on C: " + restored);

      printer.restart("q");
      var printed = printer.awaitLeader().submit(1L);
      assertEquals(1L, printed);
      trace("receipts: " + printed);

      assertEquals("Shirley", ledger.awaitLeader().submit("Shirley"));
    }
  }

  private Plan inspectOutage(ProbeNetwork probes) throws InterruptedException {
    // Spend the rest of the survey deadline waiting for the printer's missing majority.
    clock.advance(53_999 - clock.now());
    var survey = fleet.inspect("c", WAIT);
    assertEquals(59_999, clock.now());
    assertEquals(12, probes.results().size());

    var early = survey.repair("early", log.snapshot(clock.now()));
    var advice = early.forGroup("ledger").advice().explain();
    assertEquals("ledger: wait, check the probe reports", advice);
    trace(advice);

    clock.advance(1);
    assertEquals(14, probes.results().size());

    var plan = survey.repair("outage", log.snapshot(clock.now()));
    assertEquals(
        List.of(
            new Report("a", "c", Duration.ZERO, Duration.ofMinutes(1)),
            new Report("b", "c", Duration.ZERO, Duration.ofMinutes(1))),
        plan.reports());
    assertEquals(
        List.of(
            "inventory: wait, no spare in a third zone",
            "ledger: add d in east, then remove c",
            "receipts: wait, no quorum-confirmed membership"),
        plan.explain());
    plan.explain().forEach(this::trace);

    assertThrows(IllegalArgumentException.class, () -> plan.approve("receipts", "s", 0));
    assertThrows(IllegalArgumentException.class, () -> ledger.peer("4"));
    assertEquals(List.of("p", "q", "r"), printer.peer("r").status().voters());
    return plan;
  }

  private CommitPosition moveLedger(Path home, Plan plan) throws Exception {
    var approved = plan.approve("ledger", "4", 0);
    assertEquals("3", approved.retiring());

    var file = home.resolve("plan");
    var ticket = ApprovedPlan.save(file, 1, plan, List.of(approved));
    var saved = ApprovedPlan.open(file, ticket);
    assertEquals(plan, saved.plan());

    var work = home.resolve("work");
    var run = MoveJournal.start(work, saved, slots);
    var report =
        run.apply(
            (slot, left) -> ledger.startLearner(slot.approval().learner()), this::conditions, WAIT);
    assertEquals(
        List.of(
            "inventory: wait, no spare in a third zone",
            "ledger: DONE at CHECK_THREE",
            "receipts: wait, no quorum-confirmed membership"),
        report.explain());

    var move = report.forGroup("ledger").attempt().orElseThrow();
    var lists = move.views().stream().map(Membership::voters).toList();
    assertEquals(List.of(approved.original().voters(), approved.during(), approved.after()), lists);
    assertTrue(move.views().stream().allMatch(Membership::stable));
    trace("ledger: " + lists);

    var history = MoveJournal.read(work, saved, "ledger");
    var added = move.added().orElseThrow();
    var removal = move.removed().orElseThrow();
    assertEquals(added.term(), history.added().orElseThrow().term());
    assertEquals(added.index(), history.added().orElseThrow().index());
    assertEquals(removal.term(), history.removed().orElseThrow().term());
    assertEquals(removal.index(), history.removed().orElseThrow().index());
    assertTrue(added.index() < removal.index());
    trace("ledger: added at " + added.index() + ", removed at " + removal.index());

    return removal;
  }

  @Test
  void theReadingsExpireWhileTheLeaderConfirmsTheVoters() throws InterruptedException {
    try (var probes = new ProbeNetwork(clock, DESKS, WATCH, log::observe)) {
      watch(probes);
      clock.advance(60_000);
      var survey = fleet.inspect("c", WAIT);
      clock.advance(70_000 - clock.now());

      var plan = survey.repair("last-tick", log.snapshot(clock.now()));
      var approved = plan.approve("ledger", "4", 0);
      assertEquals(
          new Blocked("check the placement and probe reports"),
          slots.reserve(approved, this::conditions, WAIT));
      assertTrue(clock.now() > 70_000);
      assertEquals(Duration.ofSeconds(10), plan.reports().getFirst().age());
      assertThrows(IllegalArgumentException.class, () -> ledger.peer("4"));
    }
  }

  @Test
  void anOldObserverCannotSpeakForTheNewShift() throws InterruptedException {
    // Node 88 takes B's desk. Late results from node 12 still belong to the old shift.
    var next = new ProbeLog(Map.of(31L, "a", 88L, "b", 47L, "c", 94L, "d", 39L, "e"));
    try (var probes =
        new ProbeNetwork(
            clock,
            DESKS,
            WATCH,
            step -> {
              log.observe(step);
              next.observe(step);
            })) {
      watch(probes);
      clock.advance(60_000);
      var survey = fleet.inspect("c", WAIT);
      var plan = survey.repair("old", log.snapshot(clock.now()));
      var approved = plan.approve("ledger", "4", 0);

      var readings = next.snapshot(clock.now());
      assertEquals(List.of(plan.reports().getFirst()), readings);
      assertInstanceOf(Wait.class, survey.repair("new", readings).forGroup("ledger").advice());
      assertEquals(
          new Blocked("check the placement and probe reports"),
          slots.reserve(
              approved, () -> new Conditions(WITHOUT_C, next.snapshot(clock.now())), WAIT));

      // In the original roster E's reply puts the repair on hold.
      probes.probe(E, C);
      clock.advance(2);
      var current = log.snapshot(clock.now());
      assertEquals(3, current.size());
      assertEquals(new Report("e", "c", Duration.ZERO, Duration.ZERO), current.getLast());
      assertInstanceOf(Wait.class, survey.repair("heard", current).forGroup("ledger").advice());
      assertThrows(IllegalArgumentException.class, () -> ledger.peer("4"));
    }
  }

  @Test
  void aRefutationStopsTheReservationAndTheNextPromotion() throws InterruptedException {
    try (var probes = new ProbeNetwork(clock, DESKS, WATCH, log::observe)) {
      watch(probes);
      clock.advance(60_000);
      var first = fleet.inspect("c", WAIT).repair("first", log.snapshot(clock.now()));
      var approval = first.approve("ledger", "4", 0);

      // C answers both observers while the reservation waits for a fresh membership read.
      probes.cut(Set.of());
      probes.probe(A, C);
      probes.probe(B, C);
      assertEquals(
          new Blocked("check the placement and probe reports"),
          slots.reserve(approval, this::conditions, WAIT));
      assertThrows(IllegalArgumentException.class, () -> ledger.peer("4"));
      assertEquals(1, probes.view(AC).report().incarnation());
      assertEquals(1, probes.view(BC).report().incarnation());
      assertEquals("Steve", ledger.awaitLeader().submit("Steve"));

      clock.advance(WATCH.period());
      watch(probes);
      clock.advance(60_000);
      var second = fleet.inspect("c", WAIT).repair("second", log.snapshot(clock.now()));
      var retry = second.approve("ledger", "4", 0);
      var move = new VoterMove(slots, retry);

      var report =
          move.apply(
              (held, left) -> {
                var learner = ledger.startLearner(held.approval().learner());
                probes.cut(Set.of(BC));
                probes.probe(A, C);
                clock.advance(2);
                return learner;
              },
              this::conditions,
              WAIT);

      assertEquals(Outcome.BLOCKED, report.outcome());
      assertEquals(Stage.ADD, report.stage());
      assertEquals("check the placement and probe reports", report.reason());
      assertTrue(report.added().isEmpty());
      assertEquals(2, probes.view(AC).report().incarnation());
      assertEquals(Health.SUSPECT, probes.view(BC).report().state());
      assertTrue(ledger.peer("4").status().voters().isEmpty());
      assertEquals(retry.original(), ledger.awaitLeader().requireLeadership().readMembership(WAIT));
      assertEquals("Steve", ledger.awaitLeader().readWithQuorum());
    }
  }

  @Test
  void cAnswersDuringCatchUp() throws InterruptedException {
    // C's detector can answer while its ledger voter is down.
    ledger.crash(ledger.peer("3"));

    try (var probes = new ProbeNetwork(clock, DESKS, WATCH, log::observe)) {
      watch(probes);
      clock.advance(60_000);
      var plan = fleet.inspect("c", WAIT).repair("catch-up", log.snapshot(clock.now()));
      var approved = plan.approve("ledger", "4", 0);
      var move = new VoterMove(slots, approved);

      // Let promotion start with C's reply still on the way.
      var report =
          move.apply(
              (held, left) -> {
                var learner = ledger.startLearner(held.approval().learner());
                probes.cut(Set.of(BC));
                probes.probe(A, C);
                return learner;
              },
              this::conditions,
              WAIT);

      assertEquals(1, probes.view(AC).report().incarnation());
      assertEquals(Outcome.BLOCKED, report.outcome());
      assertEquals(Stage.REMOVE, report.stage());
      assertEquals("check the placement and probe reports", report.reason());
      assertTrue(report.removed().isEmpty());

      var four = ledger.awaitLeader().requireLeadership().readMembership(WAIT);
      assertTrue(four.stable());
      assertEquals(approved.during(), four.voters());
      assertEquals(report.added().orElseThrow().index(), four.configurationIndex());
      assertEquals("Steve", ledger.awaitLeader().submit("Steve"));
    }
  }

  @Test
  void aWakesWithAFullQueueAndCStillNeedsASnapshot() throws InterruptedException {
    var old = stock.awaitLeader().submitWithPosition(7L);
    var inventory = stock.peer("2");
    assertEquals(7L, inventory.readAtLeast(old.position(), WAIT));
    inventory.saveSnapshot();
    stock.crash(inventory);

    var leader = stock.awaitLeader();
    var count = leader.submitWithPosition(2L);
    leader.saveSnapshot();
    var settings = new Swim(3, 10, 90_000, 3, 4);
    try (var probes = new ProbeNetwork(clock, DESKS, settings, log::observe)) {
      long start = clock.now();
      probes.probe(A, C);
      probes.pause(A, 60_010);
      clock.advance(2);

      // C's reply occupies one slot. The other desks try to queue sixteen pings to A.
      for (int round = 0; round < 4; round++) {
        for (var from : List.of(B, C, D, E)) {
          probes.probe(from, A);
        }

        clock.advance(10);
      }

      assertEquals(1, probes.full());

      var survey = fleet.inspect("c", WAIT);
      assertEquals("Steve", ledger.awaitLeader().submit("Steve"));
      assertEquals(1L, printer.awaitLeader().submit(1L));

      clock.advance(start + 60_009 - clock.now());
      assertEquals(16, probes.results().size());
      assertEquals(0, probes.throttled());

      clock.advance(1);
      assertEquals(17, probes.results().size());
      assertEquals(clock.now(), probes.results().getLast().observedAt());
      assertEquals(11, probes.throttled());

      var readings = log.snapshot(clock.now());
      assertEquals(
          new Report("a", "c", Duration.ofMinutes(1), Duration.ofMillis(10)), readings.getFirst());
      assertInstanceOf(Wait.class, survey.repair("late", readings).forGroup("ledger").advice());

      probes.probe(E, C);
      clock.advance(2);
      assertTrue(
          log.snapshot(clock.now()).contains(new Report("e", "c", Duration.ZERO, Duration.ZERO)));

      var back = stock.restart("2");
      assertEquals(7L, back.readLocal());
      assertEquals(old.position().index(), back.status().snapshotIndex());
      assertEquals(9L, back.readAtLeast(count.position(), WAIT));
      assertEquals(count.position().index(), back.status().snapshotIndex());
    }
  }

  @Test
  void healthyDesksCannotGiveTheLeaderAnotherVote() throws InterruptedException {
    try (var probes = new ProbeNetwork(clock, DESKS, WATCH, log::observe)) {
      var move = fleet.inspect("c", WAIT).drain("dock").approve("ledger", "4", 1);
      var leader = ledger.awaitLeader();

      for (var id : move.original().voters()) {
        if (!id.equals(leader.localPeer())) {
          ledger.isolate(id);
        }
      }

      probes.probe(A, C);
      probes.probe(B, C);
      clock.advance(2);

      var healthy = new Conditions(Set.copyOf(NODES.values()), log.snapshot(clock.now()));
      assertEquals(
          List.of(
              new Report("a", "c", Duration.ZERO, Duration.ZERO),
              new Report("b", "c", Duration.ZERO, Duration.ZERO)),
          healthy.reports());
      assertTrue(move.canProceed(healthy.available()));

      assertEquals(
          new Blocked("no quorum-confirmed membership"), slots.reserve(move, () -> healthy, WAIT));
      var again = fleet.inspect("c", WAIT).drain("retry");
      assertInstanceOf(Wait.class, again.forGroup("ledger").advice());
      assertTrue(again.forGroup("ledger").membership().isEmpty());
      assertThrows(IllegalArgumentException.class, () -> ledger.peer("4"));
      assertEquals(8L, stock.awaitLeader().submit(8L));
      assertEquals(1L, printer.awaitLeader().submit(1L));

      ledger.healNetwork();
      assertEquals(
          move.original().voters(),
          ledger.awaitLeader().requireLeadership().readMembership(WAIT).voters());
      assertEquals("Steve", ledger.awaitLeader().submit("Steve"));
    }
  }
}
