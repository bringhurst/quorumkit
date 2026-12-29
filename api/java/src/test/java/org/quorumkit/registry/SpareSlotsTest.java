package org.quorumkit.registry;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertInstanceOf;
import static org.junit.jupiter.api.Assertions.assertSame;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.time.Duration;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;
import java.util.Set;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.Timeout;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.raft.SimulatedNetwork;
import org.quorumkit.raft.Simulation;
import org.quorumkit.registry.Placement.Host;
import org.quorumkit.registry.Placement.Report;
import org.quorumkit.registry.RaftFleet.Route;
import org.quorumkit.registry.SpareSlots.Blocked;
import org.quorumkit.registry.SpareSlots.Conditions;
import org.quorumkit.registry.SpareSlots.Held;
import org.quorumkit.registry.SpareSlots.Spare;

/// Alice and Bob both want D's last disk. Can the operator reserve it twice?
@NullMarked
@Timeout(20)
class SpareSlotsTest {
  private static final Duration WAIT = Duration.ofSeconds(5);
  private static final List<Host> HOSTS =
      List.of(
          new Host("a", "west", 0),
          new Host("b", "north", 0),
          new Host("c", "east", 0),
          new Host("d", "east", 1));
  private static final Map<String, String> PEERS = Map.of("a", "1", "b", "2", "c", "3");
  private static final Spare DISK = new Spare("ledger", "d", "4");
  private static final Conditions HEALTHY = new Conditions(Set.of("a", "b", "c", "d"), List.of());
  private static final Report A = new Report("a", "c", Duration.ZERO, Duration.ofMinutes(1));
  private static final Report B = new Report("b", "c", Duration.ZERO, Duration.ofMinutes(1));
  private static final Conditions OUTAGE = new Conditions(Set.of("a", "b", "d"), List.of(A, B));

  private static Simulation<Long, Long, Long> open(SimulatedNetwork network, String group) {
    var ledger = StateMachine.returningNewState(0L, Codec.int64(), Long::sum);
    return Simulation.group(group).voters("1", "2", "3").seed(42).openOn(network, ledger);
  }

  private static RaftFleet fleet(Simulation<?, ?, ?> ledger) {
    var route = new Route("ledger", PEERS, ledger::awaitLeader);
    return new RaftFleet(HOSTS, List.of(route), ledger::nowMillis);
  }

  @Test
  void theFourVoterStageCanBlockARepair() throws InterruptedException {
    try (var ledger = open(new SimulatedNetwork(), "ledger")) {
      ledger.crash(ledger.peer("3"));
      var fleet = fleet(ledger);
      var slots = new SpareSlots(fleet, List.of(DISK));
      var survey = fleet.inspect("c", WAIT);
      var plan = survey.repair("lunch", OUTAGE.reports());
      var strict = plan.approve("ledger", "4", 1);

      assertEquals(List.of("1", "2", "3", "4"), strict.during());
      assertEquals(List.of("1", "2", "4"), strict.after());
      assertThrows(UnsupportedOperationException.class, strict.after()::clear);
      var wait = assertInstanceOf(Blocked.class, slots.reserve(strict, () -> OUTAGE, WAIT));
      assertEquals("not enough votes during the move", wait.reason());

      var repair = survey.repair("evening", OUTAGE.reports()).approve("ledger", "4", 0);
      var missing = new Conditions(Set.of("a", "d"), OUTAGE.reports());
      assertInstanceOf(Blocked.class, slots.reserve(repair, () -> missing, WAIT));

      var reply = new Report("d", "c", Duration.ZERO, Duration.ZERO);
      var late = new Conditions(OUTAGE.available(), List.of(A, B, reply));
      assertInstanceOf(Blocked.class, slots.reserve(repair, () -> late, WAIT));

      var back = new Conditions(HEALTHY.available(), OUTAGE.reports());
      assertInstanceOf(Blocked.class, slots.reserve(repair, () -> back, WAIT));
      assertInstanceOf(Blocked.class, slots.reserve(repair, () -> HEALTHY, WAIT));

      var held = assertInstanceOf(Held.class, slots.reserve(repair, () -> OUTAGE, WAIT));
      assertEquals(repair, held.approval());
      assertEquals(OUTAGE, held.conditions());
      assertEquals(repair.original(), held.observed());
      assertThrows(IllegalArgumentException.class, () -> ledger.peer("4"));
      assertEquals(3L, ledger.awaitLeader().submit(3L));

      assertSame(held, slots.reserve(repair, () -> OUTAGE, WAIT));
      assertInstanceOf(Blocked.class, slots.reserve(repair, () -> late, WAIT));
    }
  }

  @Test
  void twoPlansCompeteForTheLastDisk() throws InterruptedException {
    var network = new SimulatedNetwork();
    try (var ledger = open(network, "ledger");
        var permits = open(network, "permits")) {
      var ledgerRoute = new Route("ledger", PEERS, ledger::awaitLeader);
      var permitRoute = new Route("permits", PEERS, permits::awaitLeader);
      var both = new RaftFleet(HOSTS, List.of(ledgerRoute, permitRoute), network::nowMillis);
      var other = new RaftFleet(HOSTS, List.of(permitRoute), network::nowMillis);
      var slots = new SpareSlots(both, List.of(DISK, new Spare("permits", "d", "4")));
      var survey = both.inspect("c", WAIT);
      var plan = survey.drain("morning");
      var ledgerMove = plan.approve("ledger", "4", 1);
      var permitMove = other.inspect("c", WAIT).drain("afternoon").approve("permits", "4", 1);
      assertThrows(IllegalArgumentException.class, () -> plan.approve("permits", "4", 1));

      var absent = new Conditions(Set.of("a", "b", "c"), List.of());
      assertInstanceOf(Blocked.class, slots.reserve(ledgerMove, () -> absent, WAIT));
      assertInstanceOf(Held.class, slots.reserve(ledgerMove, () -> HEALTHY, WAIT));

      var full = assertInstanceOf(Blocked.class, slots.reserve(permitMove, () -> HEALTHY, WAIT));
      assertEquals("no space on d", full.reason());

      var competitor = survey.drain("later").approve("ledger", "4", 1);
      var busy = assertInstanceOf(Blocked.class, slots.reserve(competitor, () -> HEALTHY, WAIT));
      assertEquals("another move for this group", busy.reason());
      assertEquals(5L, permits.awaitLeader().submit(5L));
    }
  }

  @Test
  void aPlanCanSpendTwoSlotsOnDifferentGroups() throws InterruptedException {
    var network = new SimulatedNetwork();
    try (var ledger = open(network, "ledger");
        var permits = open(network, "permits")) {
      var ledgerRoute = new Route("ledger", PEERS, ledger::awaitLeader);
      var permitRoute = new Route("permits", PEERS, permits::awaitLeader);
      var hosts = new ArrayList<>(HOSTS);
      hosts.set(3, new Host("d", "east", 2));
      var fleet = new RaftFleet(hosts, List.of(ledgerRoute, permitRoute), network::nowMillis);
      var slots = new SpareSlots(fleet, List.of(DISK, new Spare("permits", "d", "4")));
      var survey = fleet.inspect("c", WAIT);
      var plan = survey.drain("morning");
      var first = plan.approve("ledger", "4", 1);
      var held = assertInstanceOf(Held.class, slots.reserve(first, () -> HEALTHY, WAIT));
      assertSame(held, slots.reserve(first, () -> HEALTHY, WAIT));

      var reused = survey.repair("morning", OUTAGE.reports()).approve("permits", "4", 0);
      var refused = assertInstanceOf(Blocked.class, slots.reserve(reused, () -> OUTAGE, WAIT));
      assertEquals("plan ID already in use", refused.reason());

      var second = plan.approve("permits", "4", 1);
      assertInstanceOf(Held.class, slots.reserve(second, () -> HEALTHY, WAIT));
      assertEquals(4L, ledger.awaitLeader().submit(4L));
      assertEquals(0L, permits.awaitLeader().readWithQuorum());
    }
  }

  @Test
  void aDifferentSpareNeedsApproval() throws InterruptedException {
    try (var ledger = open(new SimulatedNetwork(), "ledger")) {
      var drain = fleet(ledger).inspect("c", WAIT).drain("lunch");
      var planned = drain.approve("ledger", "4", 1);
      var hosts = new ArrayList<>(HOSTS);
      hosts.add(new Host("aa", "east", 1));
      var ledgerRoute = new Route("ledger", PEERS, ledger::awaitLeader);
      var fleet = new RaftFleet(hosts, List.of(ledgerRoute), ledger::nowMillis);
      var slots = new SpareSlots(fleet, List.of(DISK, new Spare("ledger", "aa", "5")));
      var current = new Conditions(Set.of("a", "aa", "b", "c", "d"), List.of());
      assertInstanceOf(Blocked.class, slots.reserve(planned, () -> current, WAIT));

      var fresh = fleet.inspect("c", WAIT).drain("later").approve("ledger", "5", 1);
      assertEquals("aa", fresh.move().add().name());
      assertInstanceOf(Held.class, slots.reserve(fresh, () -> current, WAIT));
    }
  }

  @Test
  void checkTheHostMapAndTheActualVoterVersion() throws InterruptedException {
    try (var ledger = open(new SimulatedNetwork(), "ledger")) {
      var fleet = fleet(ledger);
      var slots = new SpareSlots(fleet, List.of(DISK));
      var drain = fleet.inspect("c", WAIT).drain("lunch");
      var approval = drain.approve("ledger", "4", 0);
      assertThrows(IllegalArgumentException.class, () -> drain.approve("ledger", "3", 0));
      assertThrows(IllegalArgumentException.class, () -> drain.approve("ledger", "4", -1));

      var unknown = drain.approve("ledger", "5", 0);
      assertInstanceOf(Blocked.class, slots.reserve(unknown, () -> HEALTHY, WAIT));

      var swap = Map.of("a", "3", "b", "2", "c", "1");
      var route = new Route("ledger", swap, ledger::awaitLeader);
      var wrong = new RaftFleet(HOSTS, List.of(route), ledger::nowMillis);
      var stale = wrong.inspect("c", WAIT).drain("wrong").approve("ledger", "4", 0);
      assertInstanceOf(Blocked.class, slots.reserve(stale, () -> HEALTHY, WAIT));

      var leader = ledger.awaitLeader().requireLeadership();
      ledger.startLearner("5");
      leader.addVoter("5", WAIT);
      leader.removeVoter("5", WAIT);
      assertEquals(approval.original().term(), leader.term());
      assertInstanceOf(Blocked.class, slots.reserve(approval, () -> HEALTHY, WAIT));

      var fresh = fleet.inspect("c", WAIT).drain("now").approve("ledger", "4", 0);
      assertInstanceOf(Held.class, slots.reserve(fresh, () -> HEALTHY, WAIT));
    }
  }

  @Test
  void anElectionExpiresTheApprovalEvenWithTheSameVoters() throws InterruptedException {
    try (var ledger = open(new SimulatedNetwork(), "ledger")) {
      var fleet = fleet(ledger);
      var slots = new SpareSlots(fleet, List.of(DISK));
      var approval = fleet.inspect("c", WAIT).drain("lunch").approve("ledger", "4", 0);
      ledger.isolate(ledger.awaitLeader().localPeer());

      var shortWait = Duration.ofMillis(1);
      var lost = assertInstanceOf(Blocked.class, slots.reserve(approval, () -> HEALTHY, shortWait));
      assertEquals("no quorum-confirmed membership", lost.reason());

      var stale = assertInstanceOf(Blocked.class, slots.reserve(approval, () -> HEALTHY, WAIT));
      assertEquals("membership changed", stale.reason());

      ledger.healNetwork();
      var fresh = fleet.inspect("c", WAIT).drain("later").approve("ledger", "4", 0);
      assertEquals(approval.original().voters(), fresh.original().voters());
      assertEquals(approval.original().configurationIndex(), fresh.original().configurationIndex());
      assertTrue(approval.original().term() < fresh.original().term());
      assertInstanceOf(Held.class, slots.reserve(fresh, () -> HEALTHY, WAIT));
    }
  }

  @Test
  void aSlowOrInterruptedCheckLeavesTheSlotFree() throws InterruptedException {
    try (var ledger = open(new SimulatedNetwork(), "ledger")) {
      var fleet = fleet(ledger);
      var slots = new SpareSlots(fleet, List.of(DISK));
      var survey = fleet.inspect("c", WAIT);
      var slow = survey.drain("late").approve("ledger", "4", 0);
      var answer =
          slots.reserve(
              slow,
              () -> {
                ledger.advanceTime(WAIT);
                return HEALTHY;
              },
              WAIT);
      assertInstanceOf(Blocked.class, answer);

      try {
        assertThrows(
            InterruptedException.class,
            () ->
                slots.reserve(
                    slow,
                    () -> {
                      Thread.currentThread().interrupt();
                      return HEALTHY;
                    },
                    WAIT));
      } finally {
        assertTrue(Thread.interrupted());
      }

      var fresh = survey.drain("retry").approve("ledger", "4", 0);
      assertInstanceOf(Held.class, slots.reserve(fresh, () -> HEALTHY, WAIT));
    }
  }
}
