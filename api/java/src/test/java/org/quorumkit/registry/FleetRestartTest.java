package org.quorumkit.registry;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertSame;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.nio.file.Path;
import java.time.Duration;
import java.util.List;
import java.util.Map;
import java.util.Set;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.AfterEach;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.Timeout;
import org.junit.jupiter.api.io.TempDir;
import org.junit.jupiter.params.ParameterizedTest;
import org.junit.jupiter.params.provider.CsvSource;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.raft.Replica;
import org.quorumkit.raft.SimulatedNetwork;
import org.quorumkit.raft.Simulation;
import org.quorumkit.registry.MoveReview.Finding;
import org.quorumkit.registry.Placement.Host;
import org.quorumkit.registry.Placement.Report;
import org.quorumkit.registry.RaftFleet.Route;
import org.quorumkit.registry.SpareSlots.Conditions;
import org.quorumkit.registry.SpareSlots.Held;
import org.quorumkit.registry.SpareSlots.Spare;
import org.quorumkit.registry.VoterMove.Stage;

/// What survives a controller crash halfway through a three-group repair? The groups share a clock
/// and use the same peer IDs. Only the ticket, files and running replicas reach the next operator.
@NullMarked
@Timeout(20)
final class FleetRestartTest {
  private static final Duration WAIT = Duration.ofSeconds(6);
  private static final List<String> NAMES = List.of("inventory", "ledger", "receipts");
  private static final Map<String, String> PEERS = Map.of("a", "1", "b", "2", "c", "3");
  private static final List<String> ORIGINAL = List.of("1", "2", "3");
  private static final List<String> FOUR = List.of("1", "2", "3", "4");
  private static final List<String> FINAL = List.of("1", "2", "4");
  private static final List<Host> HOSTS =
      List.of(
          new Host("a", "west", 0),
          new Host("b", "north", 0),
          new Host("c", "east", 0),
          new Host("d", "east", 3));

  private final SimulatedNetwork network = new SimulatedNetwork();
  private final Simulation<Long, Long, Long> inventory = group(network, "inventory", 1);
  private final Simulation<Long, Long, Long> ledger = group(network, "ledger", 42);
  private final Simulation<Long, Long, Long> receipts = group(network, "receipts", 21);

  private static Simulation<Long, Long, Long> group(
      SimulatedNetwork network, String name, int seed) {
    var total = StateMachine.returningNewState(0L, Codec.int64(), Long::sum);
    return Simulation.group(name).voters("1", "2", "3").seed(seed).openOn(network, total);
  }

  @AfterEach
  void close() {
    receipts.close();
    ledger.close();
    inventory.close();
  }

  private RaftFleet fleet(RaftFleet.FindLeader printer) {
    return new RaftFleet(
        HOSTS,
        List.of(
            new Route("inventory", PEERS, inventory::awaitLeader),
            new Route("ledger", PEERS, ledger::awaitLeader),
            new Route("receipts", PEERS, printer)),
        network::nowMillis);
  }

  private static SpareSlots slots(RaftFleet fleet) {
    var spares = NAMES.stream().map(name -> new Spare(name, "d", "4")).toList();
    return new SpareSlots(fleet, spares);
  }

  private Replica<?, ?, ?> start(Held slot, Duration left) {
    assertTrue(left.isPositive());
    var move = slot.approval();
    return switch (move.group()) {
      case "inventory" -> inventory.startLearner(move.learner());
      case "ledger" -> ledger.startLearner(move.learner());
      default -> throw new AssertionError("The printer moved");
    };
  }

  // A and B stopped hearing from C on the probe channel. C still leads the ledger.
  private Conditions probes(long observed) {
    var age = Duration.ofMillis(network.nowMillis() - observed);
    var silence = Duration.ofMinutes(1);
    var reports = List.of(new Report("a", "c", age, silence), new Report("b", "c", age, silence));
    return new Conditions(Set.of("a", "b", "d"), reports);
  }

  private ApprovedPlan.Key approve(Path home, long observed) throws Exception {
    var planner = fleet(receipts::awaitLeader);
    var plan = planner.inspect("c", WAIT).repair("lunch", probes(observed).reports());
    var selected = NAMES.stream().map(name -> plan.approve(name, "4", 0)).toList();
    return ApprovedPlan.save(home.resolve("plan"), 7, plan, selected);
  }

  private long openRegistry() throws InterruptedException {
    inventory.awaitLeader().submit(100L);
    ledger.awaitLeader().submit(200L);
    receipts.awaitLeader().submit(300L);

    assertEquals("3", ledger.awaitLeader().localPeer());
    return network.nowMillis();
  }

  // Stop on either side of each journal write. In particular, D can get a vote just before the
  // controller records WAIT_FOR_LEARNER. The next operator still sees ADD and no receipt.
  @ParameterizedTest(name = "stop at {0} with {1} on disk")
  @CsvSource({
    "START, RESERVE, ORIGINAL",
    "START, START, ORIGINAL",
    "ADD, START, ORIGINAL",
    "ADD, ADD, REVIEW_ADD",
    "WAIT_FOR_LEARNER, ADD, REVIEW_ADD",
    "WAIT_FOR_LEARNER, WAIT_FOR_LEARNER, PROMOTED",
    "CHECK_FOUR, WAIT_FOR_LEARNER, PROMOTED",
    "CHECK_FOUR, CHECK_FOUR, PROMOTED",
    "TRANSFER, CHECK_FOUR, PROMOTED",
    "TRANSFER, TRANSFER, PROMOTED",
    "RECHECK_FOUR, TRANSFER, PROMOTED",
    "RECHECK_FOUR, RECHECK_FOUR, PROMOTED",
    "REMOVE, RECHECK_FOUR, PROMOTED",
    "REMOVE, REMOVE, REVIEW_REMOVE",
    "CHECK_THREE, REMOVE, REVIEW_REMOVE",
    "CHECK_THREE, CHECK_THREE, REMOVED"
  })
  void loseController(Stage next, Stage last, Finding expected, @TempDir Path home)
      throws Exception {
    long observed = openRegistry();
    var key = approve(home, observed);
    var saved = ApprovedPlan.open(home.resolve("plan"), key);
    var journal = MoveJournal.create(home.resolve("work"), saved);

    var stop = new AssertionError("controller stopped");
    VoterMove.Progress cut =
        (group, stage, receipt) -> {
          if (group.equals("ledger") && stage == next) {
            if (last == next) {
              journal.enter(group, stage, receipt);
            }

            throw stop;
          }

          journal.enter(group, stage, receipt);
        };

    var run =
        new FleetRun(slots(fleet(receipts::awaitLeader)), saved.plan(), saved.approvals(), cut);
    assertSame(
        stop,
        assertThrows(
            AssertionError.class, () -> run.apply(this::start, () -> probes(observed), WAIT)));

    var voters =
        switch (next) {
          case START, ADD -> ORIGINAL;
          case CHECK_THREE -> FINAL;
          default -> FOUR;
        };

    if (next == Stage.START) {
      assertThrows(IllegalArgumentException.class, () -> ledger.peer("4"));
    } else if (next == Stage.ADD) {
      assertTrue(ledger.peer("4").status().voters().isEmpty());
    }

    recover(home, key, last, expected, voters);
  }

  // Stop at the printer's first lookup. The test discards the run and all in-memory reports.
  private void stopAtPrinter(
      Path home, ApprovedPlan.Key key, long observed, VoterMove.StartLearner start)
      throws Exception {
    var saved = ApprovedPlan.open(home.resolve("plan"), key);
    var stop = new AssertionError("controller stopped");
    var planner =
        fleet(time -> {
          throw stop;
        });
    var run = MoveJournal.start(home.resolve("work"), saved, slots(planner));
    assertSame(
        stop,
        assertThrows(AssertionError.class, () -> run.apply(start, () -> probes(observed), WAIT)));
  }

  @Test
  void stopAfterConfirmingTheLastThreeVoters(@TempDir Path home) throws Exception {
    long observed = openRegistry();
    var key = approve(home, observed);

    stopAtPrinter(home, key, observed, this::start);
    recover(home, key, Stage.CHECK_THREE, Finding.REMOVED, FINAL);
  }

  // Spend most of the ledger's time opening D. These two deadlines leave the joint entry on
  // the leader's disk before it applies. Lose the operator at the next group's first lookup.
  @ParameterizedTest(name = "lose both the leader and controller during {0}")
  @CsvSource({"ADD, 73, REVIEW_ADD", "REMOVE, 315, REVIEW_REMOVE"})
  void loseJointLeader(Stage stage, int millis, Finding expected, @TempDir Path home)
      throws Exception {
    long observed = openRegistry();
    var key = approve(home, observed);

    VoterMove.StartLearner slow =
        (slot, left) -> {
          if (slot.approval().group().equals("ledger")) {
            network.advanceTime(left.minusMillis(millis));
          }

          return start(slot, left);
        };
    stopAtPrinter(home, key, observed, slow);

    var leader = ledger.awaitLeader();
    var status = leader.status();
    assertEquals(stage == Stage.ADD ? ORIGINAL : FOUR, status.oldVoters());
    assertEquals(stage == Stage.ADD ? FOUR : FINAL, status.voters());
    assertTrue(status.configurationIndex() > status.appliedIndex());

    ledger.crash(leader);
    ledger.restart(leader.localPeer());

    recover(home, key, stage, expected, status.voters());
    assertTrue(ledger.awaitLeader().status().term() > status.term());
  }

  @Test
  void aReplyFromCStopsTheNextEdit(@TempDir Path home) throws Exception {
    long observed = openRegistry();
    var key = approve(home, observed);
    var saved = ApprovedPlan.open(home.resolve("plan"), key);
    var run = MoveJournal.start(home.resolve("work"), saved, slots(fleet(receipts::awaitLeader)));

    var reply = new Report("a", "c", Duration.ZERO, Duration.ZERO);
    var back = new Conditions(Set.of("a", "b", "c", "d"), List.of(reply));
    var c = ledger.peer("3");
    var report =
        run.apply(
            this::start, () -> c.status().voters().contains("4") ? back : probes(observed), WAIT);

    assertEquals(
        VoterMove.Outcome.BLOCKED, report.forGroup("ledger").attempt().orElseThrow().outcome());
    assertEquals(
        VoterMove.Outcome.BLOCKED, report.forGroup("receipts").attempt().orElseThrow().outcome());

    recover(home, key, Stage.TRANSFER, Finding.PROMOTED, FOUR);
  }

  private void recover(
      Path home, ApprovedPlan.Key key, Stage last, Finding expected, List<String> voters)
      throws Exception {
    var saved = ApprovedPlan.open(home.resolve("plan"), key);
    var work = home.resolve("work");

    receipts.isolate("1");
    receipts.isolate("2");
    network.advanceTime(WAIT);

    var rows = MoveReview.inspect(fleet(receipts::awaitLeader), work, saved, WAIT);
    assertEquals(
        List.of(Finding.REMOVED, expected, Finding.UNAVAILABLE),
        rows.stream().map(MoveReview::finding).toList());
    assertEquals(FINAL, rows.getFirst().current().orElseThrow().voters());
    assertEquals(voters, rows.get(1).current().orElseThrow().voters());
    assertTrue(rows.getLast().current().isEmpty());

    var stages = List.of(Stage.CHECK_THREE, last, Stage.RESERVE);
    for (int i = 0; i < NAMES.size(); i++) {
      var name = NAMES.get(i);
      var row = rows.get(i);
      var progress = row.progress().orElseThrow();

      assertEquals(saved.operation(name, stages.get(i)), progress.last());
      assertEquals(name, row.approval().group());
      assertEquals(
          progress.entered().contains(Stage.WAIT_FOR_LEARNER), progress.added().isPresent());
      assertEquals(stages.get(i) == Stage.CHECK_THREE, progress.removed().isPresent());

      progress
          .added()
          .ifPresent(copy -> assertEquals(saved.operation(name, Stage.ADD), copy.operation()));
      progress
          .removed()
          .ifPresent(copy -> assertEquals(saved.operation(name, Stage.REMOVE), copy.operation()));
    }

    var update = ledger.awaitLeader().submitWithPosition(1L);
    assertEquals(201L, update.result());
    assertEquals(101L, inventory.awaitLeader().submit(1L));
    assertThrows(
        IllegalArgumentException.class,
        () -> inventory.peer("4").readAtLeast(update.position(), WAIT));

    receipts.healNetwork();
    assertEquals(301L, receipts.awaitLeader().submit(1L));

    var again = MoveReview.inspect(fleet(receipts::awaitLeader), work, saved, WAIT);
    assertEquals(
        List.of(Finding.REMOVED, expected, Finding.ORIGINAL),
        again.stream().map(MoveReview::finding).toList());
    assertEquals(
        rows.stream().map(MoveReview::progress).toList(),
        again.stream().map(MoveReview::progress).toList());
    assertEquals(ORIGINAL, again.getLast().current().orElseThrow().voters());
    assertFalse(ledger.awaitLeader().status().changingVoters());
    assertThrows(IllegalArgumentException.class, () -> receipts.peer("4"));
  }
}
