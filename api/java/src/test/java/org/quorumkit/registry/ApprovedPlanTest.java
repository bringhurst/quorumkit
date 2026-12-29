package org.quorumkit.registry;

import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertNotEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardOpenOption;
import java.time.Duration;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.List;
import java.util.Map;
import java.util.Optional;
import java.util.Set;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.Timeout;
import org.junit.jupiter.api.io.TempDir;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.raft.Membership;
import org.quorumkit.raft.SimulatedNetwork;
import org.quorumkit.raft.Simulation;
import org.quorumkit.registry.Placement.Group;
import org.quorumkit.registry.Placement.Host;
import org.quorumkit.registry.Placement.Move;
import org.quorumkit.registry.Placement.Report;
import org.quorumkit.registry.Placement.Wait;
import org.quorumkit.registry.RaftFleet.Plan;
import org.quorumkit.registry.RaftFleet.Purpose;
import org.quorumkit.registry.RaftFleet.Route;
import org.quorumkit.registry.RaftFleet.Step;
import org.quorumkit.registry.SpareSlots.Conditions;
import org.quorumkit.registry.SpareSlots.Spare;
import org.quorumkit.registry.VoterMove.Stage;

/// The operator's machine stopped after D got a vote. Which four voters did Alice approve?
@NullMarked
@Timeout(20)
final class ApprovedPlanTest {
  private static final Duration WAIT = Duration.ofSeconds(6);
  private static final StateMachine<Long, Long, Long> SUM =
      StateMachine.returningNewState(0L, Codec.int64(), Long::sum);
  private static final List<Host> HOSTS =
      List.of(
          new Host("a", "west", 0),
          new Host("b", "north", 0),
          new Host("c", "east", 0),
          new Host("d", "east", 2));
  private static final Map<String, String> PEERS = Map.of("c", "3", "a", "1", "b", "2");
  private static final Conditions READY = new Conditions(Set.of("a", "b", "c", "d"), List.of());

  private static Simulation<Long, Long, Long> open(SimulatedNetwork clock, String name) {
    return Simulation.group(name).voters("1", "2", "3").seed(7).openOn(clock, SUM);
  }

  private static RaftFleet fleet(Simulation<?, ?, ?> ledger) {
    var route = new Route("ledger", PEERS, ledger::awaitLeader);
    return new RaftFleet(HOSTS, List.of(route), ledger::nowMillis);
  }

  private static Plan sunday() throws InterruptedException {
    try (var ledger = open(new SimulatedNetwork(), "ledger")) {
      return fleet(ledger).inspect("c", WAIT).drain("sunday");
    }
  }

  @Test
  void whichMoveDidAliceApprove(@TempDir Path home) throws Exception {
    var clock = new SimulatedNetwork();
    var file = home.resolve("lunch");
    Plan plan;
    ApprovedPlan.Key key;
    try (var ledger = open(clock, "ledger");
        var stock = open(clock, "inventory");
        var printer = open(clock, "receipts")) {
      var routes =
          List.of(
              new Route("ledger", PEERS, ledger::awaitLeader),
              new Route("receipts", PEERS, printer::awaitLeader),
              new Route("inventory", PEERS, stock::awaitLeader));
      var fleet = new RaftFleet(HOSTS, routes, clock::nowMillis);
      printer.crash(printer.peer("1"));
      printer.crash(printer.peer("3"));

      var reports =
          List.of(
              new Report("a", "c", Duration.ofNanos(1), Duration.ofMinutes(1)),
              new Report("b", "c", Duration.ofSeconds(2), Duration.ofSeconds(63)));
      plan = fleet.inspect("c", WAIT).repair("lunch", reports);
      var approved = new ArrayList<>(List.of(plan.approve("ledger", "鵝", 0)));
      long before = clock.nowMillis();
      key = ApprovedPlan.save(file, 7, plan, approved);
      approved.clear();

      assertEquals(before, clock.nowMillis());
      assertThrows(IllegalArgumentException.class, () -> ledger.peer("鵝"));
      assertEquals(3L, ledger.awaitLeader().submit(3L));
    }

    var saved = ApprovedPlan.open(file, key);
    assertEquals(plan, saved.plan());
    assertEquals("lunch", key.id());
    assertEquals(7, key.generation());
    assertEquals(List.of(plan.approve("ledger", "鵝", 0)), saved.approvals());
    assertThrows(UnsupportedOperationException.class, saved.approvals()::clear);
    assertTrue(saved.plan().forGroup("receipts").membership().isEmpty());
    assertThrows(IllegalArgumentException.class, () -> saved.operation("inventory", Stage.ADD));

    var approved = saved.approvals().getFirst();
    assertEquals(List.of("1", "2", "3", "鵝"), approved.during());
    assertEquals(List.of("1", "2", "鵝"), approved.after());
  }

  @Test
  void distinguishTwoChangesAndTwoGroups(@TempDir Path home) throws Exception {
    var clock = new SimulatedNetwork();
    try (var ledger = open(clock, "ledger");
        var stock = open(clock, "inventory")) {
      var fleet =
          new RaftFleet(
              HOSTS,
              List.of(
                  new Route("ledger", PEERS, ledger::awaitLeader),
                  new Route("inventory", PEERS, stock::awaitLeader)),
              clock::nowMillis);
      var plan = fleet.inspect("c", WAIT).drain("sunday");
      var approved = List.of(plan.approve("ledger", "4", 1), plan.approve("inventory", "4", 1));
      var file = home.resolve("one");
      var other = home.resolve("two");
      var key = ApprovedPlan.save(file, 1, plan, approved);
      assertEquals(key, ApprovedPlan.save(other, 1, plan, approved.reversed()));
      assertArrayEquals(Files.readAllBytes(file), Files.readAllBytes(other));

      var saved = ApprovedPlan.open(file, key);
      var add = saved.operation("ledger", Stage.ADD);
      assertEquals(add, ApprovedPlan.open(other, key).operation("ledger", Stage.ADD));
      assertNotEquals(add, saved.operation("ledger", Stage.REMOVE));
      assertNotEquals(add, saved.operation("inventory", Stage.ADD));
      assertEquals(key, add.key());
      assertEquals("ledger", add.group());
      assertEquals(Stage.ADD, add.stage());

      var slots =
          new SpareSlots(
              fleet, List.of(new Spare("ledger", "d", "4"), new Spare("inventory", "d", "4")));
      var report =
          new FleetRun(slots, saved.plan(), saved.approvals())
              .apply(
                  (held, left) ->
                      (held.approval().group().equals("ledger") ? ledger : stock).startLearner("4"),
                  () -> READY,
                  WAIT);
      assertEquals(
          List.of("inventory: DONE at CHECK_THREE", "ledger: DONE at CHECK_THREE"),
          report.explain());
    }
  }

  @Test
  void doNotApproveFourVotersOnRestart(@TempDir Path home) throws Exception {
    try (var ledger = open(new SimulatedNetwork(), "ledger")) {
      var fleet = fleet(ledger);
      var plan = fleet.inspect("c", WAIT).drain("sunday");
      var approved = plan.approve("ledger", "4", 1);
      var file = home.resolve("plan");
      var key = ApprovedPlan.save(file, 2, plan, List.of(approved));
      var d = ledger.startLearner("4");
      var leader = ledger.awaitLeader().requireLeadership();
      var receipt = leader.addVoterIfCurrent("4", approved.original(), WAIT);
      d.readAtLeast(receipt, WAIT);

      var saved = ApprovedPlan.open(file, key);
      var move = saved.approvals().getFirst();
      assertEquals(approved, move);
      assertEquals(List.of("1", "2", "3"), move.original().voters());
      assertEquals(move.during(), leader.readMembership(WAIT).voters());
      assertTrue(move.original().configurationIndex() < receipt.index());

      var slots = new SpareSlots(fleet, List.of(new Spare("ledger", "d", "4")));
      var report =
          new FleetRun(slots, saved.plan(), saved.approvals())
              .apply(
                  (held, left) -> {
                    throw new AssertionError("second learner");
                  },
                  () -> READY,
                  WAIT);
      assertEquals(List.of("ledger: BLOCKED at RESERVE, membership changed"), report.explain());
      assertEquals(move.during(), leader.readMembership(WAIT).voters());
    }
  }

  @Test
  void preserveBothSidesOfAChangeAndTheLocalTarget(@TempDir Path home) throws Exception {
    var old = List.of("1", "2", "3");
    var four = List.of("1", "2", "3", "4");
    var group = new Group("ledger", PEERS, Optional.empty());
    var joint = new Membership("ledger", 8, 37, 36, four, old, Optional.of(four));
    var step = new Step(new Wait(group, "voter change in progress"), Optional.of(joint));
    var plan = new Plan("later", "c", Purpose.DRAIN, HOSTS, List.of(), List.of(step));
    var file = home.resolve("wait");
    var key = ApprovedPlan.save(file, 5, plan, List.of());

    var saved = ApprovedPlan.open(file, key);
    assertEquals(plan, saved.plan());
    assertTrue(saved.approvals().isEmpty());
    assertThrows(IllegalArgumentException.class, () -> saved.operation("ledger", Stage.REMOVE));
  }

  @Test
  void checkEveryApprovalBeforeCreatingTheFile(@TempDir Path home) throws Exception {
    var plan = sunday();
    var approved = plan.approve("ledger", "4", 1);
    var file = home.resolve("plan");
    var other = new Plan(plan.id(), plan.host(), Purpose.REPAIR, HOSTS, List.of(), plan.steps());
    var wrong = other.approve("ledger", "4", 1);

    assertThrows(
        IllegalArgumentException.class,
        () -> ApprovedPlan.save(file, 1, plan, List.of(approved, approved)));
    assertThrows(
        IllegalArgumentException.class, () -> ApprovedPlan.save(file, 1, plan, List.of(wrong)));
    assertThrows(
        IllegalArgumentException.class, () -> ApprovedPlan.save(file, 0, plan, List.of(approved)));
    assertFalse(Files.exists(file));
  }

  @Test
  void aHostNameCanHideAChangeOfZone(@TempDir Path home) throws Exception {
    var plan = sunday();
    var original = plan.forGroup("ledger");
    var wrong = new Host("d", "west", 2);
    var move = new Move(original.advice().group(), "c", wrong);
    var step = new Step(move, original.membership());
    var changed = new Plan("sunday", "c", Purpose.DRAIN, HOSTS, List.of(), List.of(step));
    var approved = changed.approve("ledger", "4", 1);
    var file = home.resolve("plan");

    assertThrows(
        IllegalArgumentException.class,
        () -> ApprovedPlan.save(file, 1, changed, List.of(approved)));
    assertFalse(Files.exists(file));
  }

  @Test
  void checkTheFormatAndBothVoterListsAfterTheDigest(@TempDir Path home) throws Exception {
    var plan = sunday();
    var file = home.resolve("plan");
    var key = ApprovedPlan.save(file, 4, plan, List.of(plan.approve("ledger", "4", 1)));
    var bytes = Files.readAllBytes(file);
    assertEquals(plan, PlanFile.decode(bytes, key).plan());

    for (int size = 0; size < bytes.length; size++) {
      var prefix = Arrays.copyOf(bytes, size);
      assertThrows(IOException.class, () -> PlanFile.decode(prefix, key));
    }

    var extra = Arrays.copyOf(bytes, bytes.length + 1);
    assertThrows(IOException.class, () -> PlanFile.decode(extra, key));

    // A two-byte count and three one-byte names with two-byte lengths end the file.
    for (int offset : List.of(2, bytes.length - 12, bytes.length - 1)) {
      var altered = bytes.clone();
      altered[offset] ^= 1;
      assertThrows(IOException.class, () -> PlanFile.decode(altered, key));
    }
  }

  @Test
  void rejectOversizedPlansBeforeWriting(@TempDir Path home) throws Exception {
    var file = home.resolve("plan");
    var probe = new Report("a", "c", Duration.ZERO, Duration.ofMinutes(1));
    var many = Collections.nCopies(65536, probe);
    var tooMany = new Plan("many", "c", Purpose.REPAIR, HOSTS, many, List.of());
    assertThrows(IOException.class, () -> ApprovedPlan.save(file, 1, tooMany, List.of()));

    var longName = "a".repeat(65535);
    var large = new Report(longName, "c", Duration.ZERO, Duration.ZERO);
    var reports = Collections.nCopies(128, large);
    var tooLarge = new Plan("large", "c", Purpose.REPAIR, HOSTS, reports, List.of());
    assertThrows(IOException.class, () -> ApprovedPlan.save(file, 1, tooLarge, List.of()));
    assertFalse(Files.exists(file));
  }

  @Test
  void anotherPlanCanHaveTheSameNameAndGeneration(@TempDir Path home) throws Exception {
    var plan = sunday();
    var file = home.resolve("plan");
    var another = home.resolve("another");
    var approval = List.of(plan.approve("ledger", "4", 1));
    var key = ApprovedPlan.save(file, 12, plan, approval);
    var other = ApprovedPlan.save(another, 12, plan, List.of(plan.approve("ledger", "5", 1)));
    assertNotEquals(key, other);

    assertThrows(IOException.class, () -> ApprovedPlan.open(another, key));
    assertThrows(
        IOException.class,
        () -> ApprovedPlan.open(file, new ApprovedPlan.Key("sunday", 13, key.digest())));
    assertThrows(
        IOException.class,
        () -> ApprovedPlan.open(file, new ApprovedPlan.Key("evening", 12, key.digest())));
    assertThrows(IOException.class, () -> ApprovedPlan.save(file, 13, plan, approval));
    assertEquals(approval, ApprovedPlan.open(file, key).approvals());
  }

  @Test
  void missingDamagedOrLinkedFilesNeedReview(@TempDir Path home) throws Exception {
    var plan = sunday();
    var file = home.resolve("plan");
    var key = ApprovedPlan.save(file, 3, plan, List.of(plan.approve("ledger", "4", 0)));
    var bytes = Files.readAllBytes(file);
    var link = Files.createSymbolicLink(home.resolve("other"), file);
    assertThrows(IOException.class, () -> ApprovedPlan.open(link, key));
    assertThrows(IOException.class, () -> ApprovedPlan.open(home, key));

    Files.write(file, new byte[] {1}, StandardOpenOption.APPEND);
    assertThrows(IOException.class, () -> ApprovedPlan.open(file, key));
    bytes[bytes.length / 2] ^= 1;
    Files.write(file, bytes);
    assertThrows(IOException.class, () -> ApprovedPlan.open(file, key));
    Files.write(file, new byte[0]);
    assertThrows(IOException.class, () -> ApprovedPlan.open(file, key));
    Files.delete(file);
    assertThrows(IOException.class, () -> ApprovedPlan.open(file, key));
    assertFalse(Files.exists(file));
  }
}
