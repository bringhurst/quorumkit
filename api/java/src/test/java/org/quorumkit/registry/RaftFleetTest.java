package org.quorumkit.registry;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertInstanceOf;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.time.Duration;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;
import java.util.Optional;
import java.util.concurrent.atomic.AtomicInteger;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.Timeout;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.raft.OutcomeUnknownException;
import org.quorumkit.raft.Raft;
import org.quorumkit.raft.RejectedException;
import org.quorumkit.raft.RequestTimeoutException;
import org.quorumkit.raft.SimulatedNetwork;
import org.quorumkit.raft.Simulation;
import org.quorumkit.registry.Placement.Group;
import org.quorumkit.registry.Placement.Host;
import org.quorumkit.registry.Placement.Move;
import org.quorumkit.registry.Placement.Report;
import org.quorumkit.registry.Placement.Wait;
import org.quorumkit.registry.RaftFleet.Route;
import org.quorumkit.registry.RaftFleet.Step;

/// C loses power. Which leader can confirm its voters? Take the same readings to two operators.
@NullMarked
@Timeout(20)
class RaftFleetTest {
  private static final Host D = new Host("d", "east", 1);
  private static final List<Host> HOSTS =
      List.of(
          new Host("a", "west", 0),
          new Host("b", "north", 0),
          new Host("c", "east", 1),
          D,
          new Host("e", "north", 1));
  private static final Map<String, String> LEDGER_VOTERS = Map.of("a", "1", "b", "2", "c", "3");
  private static final StateMachine<Long, Long, Long> TOTAL =
      StateMachine.returningNewState(0L, Codec.int64(), Long::sum);
  private static final Duration WAIT = Duration.ofSeconds(6);

  @Test
  void twoOfTheThreeGroupsCanAnswer() throws InterruptedException {
    var network = new SimulatedNetwork();
    var names = StateMachine.returningNewState("Dave", Codec.utf8(), (old, name) -> name);
    try (var ledger =
            Simulation.group("ledger").voters("1", "2", "3").seed(42).openOn(network, names);
        var stock =
            Simulation.group("inventory").voters("1", "2", "3").seed(7).openOn(network, TOTAL);
        var receipts =
            Simulation.group("receipts").voters("p", "q", "r").seed(21).openOn(network, TOTAL)) {
      ledger.crash(ledger.peer("3"));
      stock.crash(stock.peer("2"));
      receipts.crash(receipts.peer("q"));
      receipts.crash(receipts.peer("p"));

      var routes =
          List.of(
              new Route("ledger", LEDGER_VOTERS, ledger::awaitLeader),
              new Route("inventory", Map.of("b", "1", "c", "2", "d", "3"), stock::awaitLeader),
              new Route("receipts", Map.of("a", "p", "c", "q", "e", "r"), receipts::awaitLeader));
      var fleet = new RaftFleet(HOSTS, routes, network::nowMillis);
      var survey = fleet.inspect("c", WAIT);
      assertEquals(WAIT.toMillis(), network.nowMillis());

      var drain = survey.drain("lunch");
      assertEquals("lunch", drain.id());
      assertEquals(
          List.of(
              "inventory: wait, no spare in a third zone",
              "ledger: add d in east, then remove c",
              "receipts: wait, no quorum-confirmed membership"),
          drain.explain());

      var row = drain.forGroup("ledger");
      var move = assertInstanceOf(Move.class, row.advice());
      assertEquals(D, move.add());
      assertEquals(LEDGER_VOTERS, move.group().voters());
      assertThrows(
          IllegalArgumentException.class,
          () -> new Step(move, drain.forGroup("inventory").membership()));

      var approval = row.membership().orElseThrow();
      assertEquals("ledger", approval.group());
      assertEquals(approval.term(), move.group().confirmed().orElseThrow().term());
      assertEquals(
          approval.configurationIndex(),
          move.group().confirmed().orElseThrow().configurationIndex());
      assertTrue(drain.forGroup("receipts").membership().isEmpty());
      assertEquals("inventory", drain.forGroup("inventory").membership().orElseThrow().group());

      var probes =
          new ArrayList<>(
              List.of(
                  new Report("a", "c", Duration.ZERO, Duration.ofMinutes(1)),
                  new Report("b", "c", Duration.ZERO, Duration.ofMinutes(1))));
      var repair = survey.repair("outage", probes);
      probes.add(new Report("e", "c", Duration.ZERO, Duration.ZERO));
      assertEquals(2, repair.reports().size());
      assertEquals(drain.steps(), repair.steps());
      assertInstanceOf(Wait.class, survey.repair("heard-c", probes).forGroup("ledger").advice());
      assertThrows(UnsupportedOperationException.class, repair.steps()::clear);
      assertThrows(UnsupportedOperationException.class, repair.reports()::clear);
      assertThrows(IllegalArgumentException.class, () -> drain.forGroup("permits"));
      assertEquals(WAIT.toMillis(), network.nowMillis());

      // A plan starts no learner. Use the saved read to make a later manual edit.
      var leader = ledger.awaitLeader().requireLeadership();
      assertEquals(approval, leader.readMembership(WAIT));
      assertEquals("Steve", leader.submit("Steve"));
      assertEquals(2L, stock.awaitLeader().submit(2L));

      ledger.startLearner("4");
      leader.addVoterIfCurrent("4", approval, WAIT);
      assertEquals(3, approval.voters().size());
      assertThrows(RejectedException.class, () -> leader.removeVoterIfCurrent("3", approval, WAIT));
      assertThrows(
          IllegalArgumentException.class,
          () -> new Step(move, Optional.of(leader.readMembership(WAIT))));
      assertEquals(3, stock.awaitLeader().requireLeadership().readMembership(WAIT).voters().size());
    }
  }

  @Test
  void splitOneDeadlineBetweenGroupsAndChargeDiscoveryToTheRead() throws InterruptedException {
    var network = new SimulatedNetwork();
    try (var ledger = Simulation.group("ledger").voters("1", "2", "3").openOn(network, TOTAL)) {
      var leader = ledger.awaitLeader();
      ledger.isolate(leader.localPeer());
      var stalled =
          new Route(
              "inventory",
              LEDGER_VOTERS,
              time -> {
                assertEquals(Duration.ofMillis(50), time);
                network.advanceTime(time);
                throw new RequestTimeoutException();
              });
      var slow =
          new Route(
              "ledger",
              LEDGER_VOTERS,
              time -> {
                network.advanceTime(Duration.ofMillis(35));
                return leader;
              });

      long start = network.nowMillis();
      var fleet = new RaftFleet(HOSTS, List.of(slow, stalled), network::nowMillis);
      var plan = fleet.inspect("c", Duration.ofMillis(100)).drain("lunch");
      assertEquals(100, network.nowMillis() - start);
      assertTrue(plan.steps().stream().allMatch(step -> step.membership().isEmpty()));
      assertTrue(leader.status().leaderReady());
    }
  }

  @Test
  void anEarlierStallLeavesTimeForTheNextGroup() throws InterruptedException {
    var network = new SimulatedNetwork();
    try (var ledger = Simulation.group("ledger").voters("1", "2", "3").openOn(network, TOTAL);
        var stock = Simulation.group("inventory").voters("1", "2", "3").openOn(network, TOTAL)) {
      stock.isolate("1");
      stock.isolate("2");
      var routes =
          List.of(
              new Route("ledger", LEDGER_VOTERS, ledger::awaitLeader),
              new Route("inventory", LEDGER_VOTERS, stock::awaitLeader));
      var fleet = new RaftFleet(HOSTS, routes, network::nowMillis);

      var plan = fleet.inspect("c", WAIT).drain("lunch");
      assertTrue(plan.forGroup("inventory").membership().isEmpty());
      assertInstanceOf(Move.class, plan.forGroup("ledger").advice());
      assertTrue(network.nowMillis() > 3000 && network.nowMillis() < 3100);
    }
  }

  @Test
  void aLocalRouteCannotStandInForTheGroupOrItsVoters() throws InterruptedException {
    var network = new SimulatedNetwork();
    try (var ledger = Simulation.group("ledger").voters("1", "2", "3").openOn(network, TOTAL)) {
      var stale = new Route("ledger", Map.of("a", "1", "b", "2", "c", "4"), ledger::awaitLeader);
      var wrong = new Route("inventory", LEDGER_VOTERS, ledger::awaitLeader);
      var fleet = new RaftFleet(HOSTS, List.of(stale, wrong), network::nowMillis);
      var plan = fleet.inspect("c", WAIT).drain("lunch");
      var stock = plan.forGroup("inventory");
      assertTrue(stock.membership().isEmpty());
      assertInstanceOf(Wait.class, stock.advice());

      var row = plan.forGroup("ledger");
      assertEquals(List.of("1", "2", "3"), row.membership().orElseThrow().voters());
      assertEquals(
          "voters differ from inventory", assertInstanceOf(Wait.class, row.advice()).reason());
      assertTrue(row.advice().group().confirmed().isEmpty());
    }
  }

  @Test
  void aLearnerCanCatchUpWhileTheOperatorWaits() throws InterruptedException {
    var network = new SimulatedNetwork();
    try (var ledger = Simulation.group("ledger").voters("1", "2", "3").openOn(network, TOTAL)) {
      var leader = ledger.awaitLeader().requireLeadership();
      var route = new Route("ledger", LEDGER_VOTERS, ledger::awaitLeader);
      var fleet = new RaftFleet(HOSTS, List.of(route), network::nowMillis);
      var first = fleet.inspect("c", WAIT).drain("morning").forGroup("ledger");
      var move = assertInstanceOf(Move.class, first.advice());
      assertThrows(IllegalArgumentException.class, () -> new Step(move, Optional.empty()));
      var missing = new Move(new Group("ledger", LEDGER_VOTERS, Optional.empty()), "c", D);
      assertThrows(IllegalArgumentException.class, () -> new Step(missing, Optional.empty()));

      ledger.startLearner("4");
      ledger.isolate("4");
      assertThrows(OutcomeUnknownException.class, () -> leader.addVoter("4", Duration.ofMillis(1)));
      var busy = fleet.inspect("c", WAIT).drain("lunch").forGroup("ledger");
      assertEquals(
          "voter change in progress", assertInstanceOf(Wait.class, busy.advice()).reason());
      assertFalse(busy.membership().orElseThrow().stable());
      assertThrows(IllegalArgumentException.class, () -> new Step(move, busy.membership()));

      ledger.healNetwork();
      network.advanceTime(Duration.ofSeconds(2));
      var later = fleet.inspect("c", WAIT).drain("evening").forGroup("ledger");
      assertInstanceOf(Wait.class, later.advice());
      assertTrue(later.membership().orElseThrow().stable());
      assertThrows(IllegalArgumentException.class, () -> new Step(move, later.membership()));

      leader.removeVoter("4", WAIT);
      var back = fleet.inspect("c", WAIT).drain("closing").forGroup("ledger");
      assertInstanceOf(Move.class, back.advice());
      assertEquals(
          first.membership().orElseThrow().voters(), back.membership().orElseThrow().voters());
      assertThrows(IllegalArgumentException.class, () -> new Step(move, back.membership()));
    }
  }

  @Test
  void onlyCallEnrolledGroupsOnTheRequestedHost() throws InterruptedException {
    var calls = new AtomicInteger();
    var route =
        new Route(
            "ledger",
            LEDGER_VOTERS,
            time -> {
              calls.incrementAndGet();
              throw new InterruptedException("Operator canceled");
            });
    var second = new Route("visits", LEDGER_VOTERS, route.leader());
    var fleet = new RaftFleet(HOSTS, List.of(route, second), () -> 0);
    assertThrows(
        IllegalArgumentException.class, () -> new RaftFleet(HOSTS, List.of(route, route), () -> 0));
    assertThrows(
        IllegalArgumentException.class,
        () -> new RaftFleet(List.of(D, D), List.of(route), () -> 0));
    assertThrows(IllegalArgumentException.class, () -> fleet.inspect("unknown", WAIT));
    assertThrows(IllegalArgumentException.class, () -> fleet.inspect("a", Duration.ZERO));
    assertTrue(fleet.inspect("d", WAIT).drain("lunch").steps().isEmpty());
    assertEquals(0, calls.get());

    assertThrows(InterruptedException.class, () -> fleet.inspect("c", WAIT));
    assertEquals(1, calls.get());
  }

  @Test
  void aLiveVoterStaysOpenAfterTheSurvey() throws InterruptedException {
    try (var till = Raft.inMemory("till").open(TOTAL)) {
      var route = new Route("till", Map.of("c", "local"), time -> till);
      var fleet = new RaftFleet(HOSTS, List.of(route), () -> System.nanoTime() / 1_000_000);
      var plan = fleet.inspect("c", WAIT).drain("lunch");
      var step = plan.forGroup("till");
      assertEquals("expected three voters", assertInstanceOf(Wait.class, step.advice()).reason());
      assertEquals(till.requireLeadership().readMembership(WAIT), step.membership().orElseThrow());
      assertEquals(2L, till.submit(2L));
    }
  }
}
