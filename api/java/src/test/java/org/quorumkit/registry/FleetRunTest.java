package org.quorumkit.registry;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertSame;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.io.IOException;
import java.time.Duration;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.concurrent.atomic.AtomicLong;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.AfterEach;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.Timeout;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.raft.Replica;
import org.quorumkit.raft.RequestTimeoutException;
import org.quorumkit.raft.SimulatedNetwork;
import org.quorumkit.raft.Simulation;
import org.quorumkit.registry.Placement.Host;
import org.quorumkit.registry.Placement.Report;
import org.quorumkit.registry.RaftFleet.Plan;
import org.quorumkit.registry.RaftFleet.Route;
import org.quorumkit.registry.SpareSlots.Conditions;
import org.quorumkit.registry.SpareSlots.Held;
import org.quorumkit.registry.SpareSlots.Spare;
import org.quorumkit.registry.VoterMove.Outcome;
import org.quorumkit.registry.VoterMove.Stage;

/// C has three voters. If the first group loses its quorum, can the other two still move?
@NullMarked
@Timeout(20)
final class FleetRunTest {
  private static final Duration WAIT = Duration.ofSeconds(6);
  private static final Conditions READY =
      new Conditions(Set.of("a", "b", "c", "d", "e", "f"), List.of());
  private static final List<Host> HOSTS =
      List.of(
          new Host("a", "west", 0),
          new Host("b", "north", 0),
          new Host("c", "east", 0),
          new Host("d", "east", 2),
          new Host("e", "north", 0),
          new Host("f", "west", 1));
  private static final List<Spare> SPARES =
      List.of(
          new Spare("ledger", "d", "4"),
          new Spare("inventory", "f", "4"),
          new Spare("receipts", "d", "s"));
  private static final StateMachine<Long, Long, Long> TOTAL =
      StateMachine.returningNewState(0L, Codec.int64(), Long::sum);

  private final SimulatedNetwork network = new SimulatedNetwork();
  private final Simulation<String, String, String> ledger =
      Simulation.group("ledger")
          .voters("1", "2", "3")
          .seed(42)
          .openOn(
              network, StateMachine.returningNewState("Dave", Codec.utf8(), (old, name) -> name));
  private final Simulation<Long, Long, Long> stock =
      Simulation.group("inventory").voters("1", "2", "3").seed(7).openOn(network, TOTAL);
  private final Simulation<Long, Long, Long> receipts =
      Simulation.group("receipts").voters("p", "q", "r").seed(21).openOn(network, TOTAL);
  private final List<Route> routes =
      List.of(
          new Route("ledger", Map.of("a", "1", "b", "2", "c", "3"), ledger::awaitLeader),
          new Route("inventory", Map.of("b", "1", "c", "2", "d", "3"), stock::awaitLeader),
          new Route("receipts", Map.of("a", "p", "c", "q", "e", "r"), receipts::awaitLeader));
  private final RaftFleet fleet = new RaftFleet(HOSTS, routes, network::nowMillis);
  private final SpareSlots slots = new SpareSlots(fleet, SPARES);
  private final List<String> started = new ArrayList<>();

  @AfterEach
  void close() {
    receipts.close();
    stock.close();
    ledger.close();
  }

  private Replica<?, ?, ?> start(Held slot, Duration left) {
    assertTrue(left.isPositive());
    var move = slot.approval();
    started.add(move.group());

    return switch (move.group()) {
      case "inventory" -> stock.startLearner(move.learner());
      case "ledger" -> ledger.startLearner(move.learner());
      case "receipts" -> receipts.startLearner(move.learner());
      default -> throw new AssertionError(move.group());
    };
  }

  private Plan sunday() throws InterruptedException {
    return fleet.inspect("c", WAIT).drain("sunday");
  }

  private FleetRun all() throws InterruptedException {
    var plan = sunday();
    return new FleetRun(
        slots,
        plan,
        List.of(
            plan.approve("receipts", "s", 1),
            plan.approve("ledger", "4", 1),
            plan.approve("inventory", "4", 1)));
  }

  @Test
  void eachReceiptBelongsToOneGroup() throws InterruptedException {
    var run = all();
    assertEquals("Steve", ledger.awaitLeader().submit("Steve"));
    assertEquals(7L, stock.awaitLeader().submit(7L));
    assertEquals(1L, receipts.awaitLeader().submit(1L));

    var report = run.apply(this::start, () -> READY, WAIT);

    assertEquals("sunday", report.plan().id());
    assertEquals(List.of("inventory", "ledger", "receipts"), started);
    assertEquals(
        List.of(
            "inventory: DONE at CHECK_THREE",
            "ledger: DONE at CHECK_THREE",
            "receipts: DONE at CHECK_THREE"),
        report.explain());

    var ledgerMove = report.forGroup("ledger").attempt().orElseThrow().removed().orElseThrow();
    var count = report.forGroup("inventory").attempt().orElseThrow().removed().orElseThrow();
    var printed = report.forGroup("receipts").attempt().orElseThrow().removed().orElseThrow();

    assertEquals("Steve", ledger.peer("4").readAtLeast(ledgerMove, WAIT));
    assertEquals(7L, stock.peer("4").readAtLeast(count, WAIT));
    assertEquals(1L, receipts.peer("s").readAtLeast(printed, WAIT));
    assertThrows(
        IllegalArgumentException.class, () -> stock.peer("4").readAtLeast(ledgerMove, WAIT));
    assertThrows(IllegalArgumentException.class, () -> receipts.peer("s").readAtLeast(count, WAIT));
    assertThrows(IllegalArgumentException.class, () -> report.forGroup("permits"));
    assertThrows(UnsupportedOperationException.class, report.groups()::clear);

    ledger.crash(ledger.peer("3"));
    stock.crash(stock.peer("2"));
    receipts.crash(receipts.peer("q"));
    assertEquals("Shirley", ledger.awaitLeader().submit("Shirley"));
    assertEquals(9L, stock.awaitLeader().submit(2L));
    assertEquals(2L, receipts.awaitLeader().submit(1L));
  }

  @Test
  void fileCorrectionsWhileMovingThePrinters() throws InterruptedException {
    var run = all();
    var report =
        run.apply(
            (held, left) -> {
              var learner = start(held, left);
              switch (held.approval().group()) {
                case "inventory" -> assertEquals("Steve", ledger.awaitLeader().submit("Steve"));
                case "ledger" -> assertEquals(7L, stock.awaitLeader().submit(7L));
                case "receipts" -> {
                  assertEquals(7L, stock.awaitLeader().readWithQuorum());
                  assertEquals("Shirley", ledger.awaitLeader().submit("Shirley"));
                }
                default -> throw new AssertionError(held.approval());
              }

              return learner;
            },
            () -> READY,
            WAIT);

    for (var group : report.groups()) {
      assertEquals(Outcome.DONE, group.attempt().orElseThrow().outcome());
    }

    assertEquals("Shirley", ledger.awaitLeader().readWithQuorum());
    assertEquals(7L, stock.awaitLeader().readWithQuorum());
    assertEquals(0L, receipts.awaitLeader().readWithQuorum());
  }

  @Test
  void aLostQuorumGetsOneShareOfTheDeadline() throws InterruptedException {
    var run = all();
    stock.crash(stock.peer("1"));
    stock.crash(stock.peer("3"));

    long before = network.nowMillis();
    var report = run.apply(this::start, () -> READY, WAIT);

    assertEquals(List.of("ledger", "receipts"), started);
    assertEquals(
        List.of(
            "inventory: TIMED_OUT at RESERVE",
            "ledger: DONE at CHECK_THREE",
            "receipts: DONE at CHECK_THREE"),
        report.explain());

    long elapsed = network.nowMillis() - before;
    assertTrue(elapsed >= 2000 && elapsed < 3000);
    assertEquals(List.of("1", "2", "3"), stock.peer("2").status().voters());
    assertEquals("Steve", ledger.awaitLeader().submit("Steve"));
  }

  @Test
  void onlyApprovedGroupsShareTheTime() throws InterruptedException {
    var plan = sunday();
    var selected = List.of(plan.approve("ledger", "4", 1), plan.approve("inventory", "4", 1));
    var clock = new AtomicLong();
    var calls = new ArrayList<String>();

    // Each clock read costs a millisecond. Lose both replies at the requested deadlines.
    var slow = new ArrayList<Route>();
    for (var route : routes) {
      slow.add(
          new Route(
              route.enrolled(),
              time -> {
                long stop = clock.addAndGet(time.toMillis());
                calls.add(route.enrolled().name() + " at " + stop);
                throw new RequestTimeoutException();
              }));
    }

    var timed = new RaftFleet(HOSTS, slow, clock::incrementAndGet);
    var run = new FleetRun(new SpareSlots(timed, SPARES), plan, selected);
    var report = run.apply(this::start, () -> READY, Duration.ofMillis(101));

    assertEquals(List.of("inventory at 52", "ledger at 102"), calls);
    assertEquals(
        List.of(
            "inventory: TIMED_OUT at RESERVE",
            "ledger: TIMED_OUT at RESERVE",
            "receipts: not approved"),
        report.explain());
    assertTrue(started.isEmpty());
  }

  @Test
  void aSlowHostCannotRenewTheWindow() throws InterruptedException {
    var run = all();
    var report =
        run.apply(
            (held, left) -> {
              var learner = start(held, left);
              network.advanceTime(WAIT);
              return learner;
            },
            () -> READY,
            WAIT);

    assertEquals(List.of("inventory"), started);
    assertEquals(
        List.of(
            "inventory: TIMED_OUT at ADD",
            "ledger: TIMED_OUT at RESERVE",
            "receipts: TIMED_OUT at RESERVE"),
        report.explain());
    assertTrue(stock.peer("4").status().voters().isEmpty());
    assertEquals(List.of("1", "2", "3"), stock.awaitLeader().status().voters());
  }

  @Test
  void aLatePromotionDoesNotUndoTwoRemovals() throws InterruptedException {
    var run = all();
    long end = network.nowMillis() + WAIT.toMillis();
    var report =
        run.apply(
            (held, left) -> {
              var d = start(held, left);
              if (held.approval().group().equals("receipts")) {
                network.advanceTime(left.minusMillis(1));
              }

              return d;
            },
            () -> READY,
            WAIT);

    assertEquals(end, network.nowMillis());
    assertEquals(
        List.of(
            "inventory: DONE at CHECK_THREE",
            "ledger: DONE at CHECK_THREE",
            "receipts: UNKNOWN at ADD"),
        report.explain());

    network.advanceTime(WAIT);
    assertEquals(List.of("1", "3", "4"), stock.awaitLeader().status().voters());
    assertEquals(List.of("1", "2", "4"), ledger.awaitLeader().status().voters());
    assertEquals(
        List.of("p", "q", "r", "s"),
        receipts.awaitLeader().requireLeadership().readMembership(WAIT).voters());
    assertEquals(report, run.report());
  }

  @Test
  void keepThePlanForGroupsThatHaveToWait() throws InterruptedException {
    receipts.crash(receipts.peer("p"));
    receipts.crash(receipts.peer("q"));

    var plan = sunday();
    var approved = new ArrayList<>(List.of(plan.approve("ledger", "4", 1)));
    var run = new FleetRun(slots, plan, approved);
    approved.clear();
    var report = run.apply(this::start, () -> READY, WAIT);

    assertEquals(List.of("ledger"), started);
    assertEquals(
        List.of(
            "inventory: not approved",
            "ledger: DONE at CHECK_THREE",
            "receipts: wait, no quorum-confirmed membership"),
        report.explain());
    assertEquals(plan.forGroup("receipts"), report.forGroup("receipts").step());
    assertTrue(report.forGroup("inventory").attempt().isEmpty());
    assertEquals(3L, stock.awaitLeader().submit(3L));
    assertThrows(IllegalArgumentException.class, () -> stock.peer("4"));
  }

  @Test
  void aReplyFromCStopsTheNextRepair() throws InterruptedException {
    ledger.crash(ledger.peer("3"));
    stock.crash(stock.peer("2"));
    receipts.crash(receipts.peer("q"));

    var reports =
        List.of(
            new Report("a", "c", Duration.ZERO, Duration.ofMinutes(1)),
            new Report("b", "c", Duration.ZERO, Duration.ofMinutes(1)));
    var outage = new Conditions(Set.of("a", "b", "d", "e", "f"), reports);
    var plan = fleet.inspect("c", WAIT).repair("lunch", reports);
    var run =
        new FleetRun(
            slots, plan, List.of(plan.approve("ledger", "4", 0), plan.approve("receipts", "s", 0)));

    var ledgerLeader = ledger.awaitLeader();
    var report =
        run.apply(
            this::start, () -> ledgerLeader.status().voters().contains("3") ? outage : READY, WAIT);

    assertEquals(List.of("ledger"), started);
    var ledgerMove = report.forGroup("ledger").attempt().orElseThrow();
    assertEquals(Outcome.DONE, ledgerMove.outcome());

    var printer = report.forGroup("receipts").attempt().orElseThrow();
    assertEquals(Outcome.BLOCKED, printer.outcome());
    assertEquals(Stage.RESERVE, printer.stage());
    assertEquals(List.of(READY), printer.conditions());
    assertEquals(
        "receipts: BLOCKED at RESERVE, check the placement and probe reports",
        report.forGroup("receipts").explain());
    assertEquals(1L, receipts.awaitLeader().submit(1L));
  }

  @Test
  void aBrokenDiskStopsJustOneMove() throws InterruptedException {
    var run = all();
    assertThrows(IllegalStateException.class, run::report);
    assertThrows(
        IllegalArgumentException.class, () -> run.apply(this::start, () -> READY, Duration.ZERO));

    var report =
        run.apply(
            (held, left) -> {
              if (held.approval().group().equals("inventory")) {
                assertThrows(
                    IllegalStateException.class, () -> run.apply(this::start, () -> READY, WAIT));
                throw new IOException("disk full");
              }

              return start(held, left);
            },
            () -> READY,
            WAIT);

    assertEquals(List.of("ledger", "receipts"), started);
    assertEquals(
        List.of(
            "inventory: FAILED at START, java.io.IOException: disk full",
            "ledger: DONE at CHECK_THREE",
            "receipts: DONE at CHECK_THREE"),
        report.explain());
    assertEquals(4L, stock.awaitLeader().submit(4L));
    assertThrows(IllegalArgumentException.class, () -> stock.peer("4"));
  }

  @Test
  void anUnconfirmedAdditionCanFinishDuringTheNextMove() throws InterruptedException {
    var run = all();
    var report =
        run.apply(
            (held, left) -> {
              var learner = start(held, left);
              if (held.approval().group().equals("inventory")) {
                network.advanceTime(left.minusMillis(1));
              }

              return learner;
            },
            () -> READY,
            WAIT);

    assertEquals(
        List.of(
            "inventory: UNKNOWN at ADD",
            "ledger: DONE at CHECK_THREE",
            "receipts: DONE at CHECK_THREE"),
        report.explain());
    var pending = report.forGroup("inventory").attempt().orElseThrow();
    assertTrue(pending.added().isEmpty());
    assertTrue(pending.removed().isEmpty());

    var four = stock.awaitLeader().requireLeadership().readMembership(WAIT);
    assertTrue(four.stable());
    assertEquals(pending.approval().during(), four.voters());
    assertSame(report, run.apply(this::start, () -> READY, WAIT));
  }

  @Test
  void interruptionStopsTheRunAndKeepsEarlierReceipts() throws InterruptedException {
    var run = all();
    try {
      assertThrows(
          InterruptedException.class,
          () ->
              run.apply(
                  (held, left) -> {
                    var learner = start(held, left);
                    if (held.approval().group().equals("ledger")) {
                      throw new InterruptedException("operator stopped");
                    }

                    return learner;
                  },
                  () -> READY,
                  WAIT));
    } finally {
      assertTrue(Thread.interrupted());
    }

    var report = run.report();
    assertEquals(
        List.of(
            "inventory: DONE at CHECK_THREE",
            "ledger: INTERRUPTED at START",
            "receipts: not started"),
        report.explain());
    assertTrue(report.forGroup("inventory").attempt().orElseThrow().removed().isPresent());
    assertTrue(report.forGroup("receipts").approval().isPresent());
    assertTrue(report.forGroup("receipts").attempt().isEmpty());
    assertEquals(List.of("inventory", "ledger"), started);
    assertTrue(ledger.peer("4").status().voters().isEmpty());
    assertEquals(1L, receipts.awaitLeader().submit(1L));

    long now = network.nowMillis();
    assertSame(report, run.apply(this::start, () -> READY, Duration.ZERO));
    assertEquals(now, network.nowMillis());
    assertEquals(List.of("inventory", "ledger"), started);
  }

  @Test
  void checkAllApprovalsBeforeTouchingTheFirstGroup() throws InterruptedException {
    var survey = fleet.inspect("c", WAIT);
    var plan = survey.drain("sunday");
    var ledgerMove = plan.approve("ledger", "4", 1);
    var other =
        survey.repair(
            "sunday",
            List.of(
                new Report("a", "c", Duration.ZERO, Duration.ofMinutes(1)),
                new Report("b", "c", Duration.ZERO, Duration.ofMinutes(1))));
    var printer = other.approve("receipts", "s", 0);
    long now = network.nowMillis();

    assertThrows(
        IllegalArgumentException.class,
        () -> new FleetRun(slots, plan, List.of(ledgerMove, ledgerMove)));
    assertThrows(
        IllegalArgumentException.class,
        () -> new FleetRun(slots, plan, List.of(ledgerMove, printer)));
    assertEquals(now, network.nowMillis());
    assertTrue(started.isEmpty());
  }
}
