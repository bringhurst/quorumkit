package org.quorumkit.registry;

import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.nio.file.Files;
import java.nio.file.Path;
import java.time.Duration;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;
import java.util.Optional;
import java.util.Set;
import java.util.concurrent.atomic.AtomicInteger;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.AfterEach;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.Timeout;
import org.junit.jupiter.api.io.TempDir;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.raft.Membership;
import org.quorumkit.raft.OutcomeUnknownException;
import org.quorumkit.raft.SimulatedNetwork;
import org.quorumkit.raft.Simulation;
import org.quorumkit.registry.MoveReview.Finding;
import org.quorumkit.registry.Placement.Host;
import org.quorumkit.registry.RaftFleet.Route;
import org.quorumkit.registry.SpareSlots.Conditions;
import org.quorumkit.registry.SpareSlots.Spare;
import org.quorumkit.registry.VoterMove.Outcome;
import org.quorumkit.registry.VoterMove.Stage;

/// Did C leave before the operator lost power? Reopen the files and ask the current leader.
@NullMarked
@Timeout(20)
final class MoveReviewTest {
  private static final Duration WAIT = Duration.ofSeconds(6);
  private static final Conditions READY = new Conditions(Set.of("a", "b", "c", "d"), List.of());
  private static final StateMachine<Long, Long, Long> TOTAL =
      StateMachine.returningNewState(0L, Codec.int64(), Long::sum)
          .snapshotsWith("sum/1", Codec.int64());
  private static final Map<String, String> PEERS = Map.of("a", "1", "b", "2", "c", "3");
  private static final List<Host> HOSTS =
      List.of(
          new Host("a", "west", 0),
          new Host("b", "north", 0),
          new Host("c", "east", 0),
          new Host("d", "east", 3));

  private final SimulatedNetwork network = new SimulatedNetwork();
  private final Simulation<Long, Long, Long> ledger =
      Simulation.group("ledger").voters("1", "2", "3").seed(42).openOn(network, TOTAL);
  private final Route route = new Route("ledger", PEERS, ledger::awaitLeader);

  @AfterEach
  void close() {
    ledger.close();
  }

  private RaftFleet fleet(Route... routes) {
    return new RaftFleet(HOSTS, List.of(routes), network::nowMillis);
  }

  private record Window(Path file, ApprovedPlan.Key key, Path work, FleetRun run) {
    ApprovedPlan reopen() throws Exception {
      return ApprovedPlan.open(file, key);
    }
  }

  private Window prepare(Path home, Route... routes) throws Exception {
    var planner = fleet(routes);
    var plan = planner.inspect("c", WAIT).drain("sunday");
    var approvals =
        plan.steps().stream()
            .map(step -> plan.approve(step.advice().group().name(), "4", 1))
            .toList();
    var spares = approvals.stream().map(move -> new Spare(move.group(), "d", "4")).toList();

    var file = home.resolve("plan");
    var key = ApprovedPlan.save(file, 7, plan, approvals);
    var work = home.resolve("work");
    var run =
        MoveJournal.start(work, ApprovedPlan.open(file, key), new SpareSlots(planner, spares));
    return new Window(file, key, work, run);
  }

  private MoveReview inspect(Window window) throws Exception {
    var saved = window.reopen();
    var rows = MoveReview.inspect(fleet(route), window.work(), saved, WAIT);
    assertEquals(1, rows.size());
    var row = rows.getFirst();
    assertEquals(window.key(), row.ticket());
    assertEquals(saved.approvals().getFirst(), row.approval());
    return row;
  }

  private VoterMove.Report run(Window window, Duration time) throws InterruptedException {
    var result = window.run().apply((held, left) -> ledger.startLearner("4"), () -> READY, time);
    return result.forGroup("ledger").attempt().orElseThrow();
  }

  @Test
  void openingTheFilesDoesNotStartTheLearner(@TempDir Path home) throws Exception {
    var window = prepare(home, route);
    ledger.awaitLeader().submit(7L);
    var row = inspect(window);
    assertEquals(Finding.ORIGINAL, row.finding());
    assertEquals(Stage.RESERVE, row.progress().orElseThrow().last().stage());

    assertTrue(
        row.current().orElseThrow().appliedIndex() > row.approval().original().appliedIndex());
    assertThrows(IllegalArgumentException.class, () -> ledger.peer("4"));
  }

  @Test
  void theLeaderDiesAfterAddingD(@TempDir Path home) throws Exception {
    var window = prepare(home, route);
    var calls = new AtomicInteger();
    var paused = new Conditions(Set.of("a", "b", "c"), List.of());
    var result =
        window
            .run()
            .apply(
                (held, left) -> ledger.startLearner("4"),
                () -> calls.incrementAndGet() == 3 ? paused : READY,
                WAIT);
    var attempt = result.forGroup("ledger").attempt().orElseThrow();
    assertEquals(Stage.TRANSFER, attempt.stage());
    assertEquals(Outcome.BLOCKED, attempt.outcome());
    var receipt = attempt.added().orElseThrow();

    ledger.crash(ledger.peer("3"));
    var next = ledger.awaitLeader();
    assertEquals(7L, next.submit(7L));

    var file = window.work().resolve("0");
    var bytes = Files.readAllBytes(file);
    var row = inspect(window);
    assertEquals(Finding.PROMOTED, row.finding());
    var four = row.current().orElseThrow();
    assertTrue(four.term() > receipt.term());
    assertEquals(receipt.index(), four.configurationIndex());
    assertEquals(row.approval().during(), four.voters());
    assertEquals(receipt.term(), row.progress().orElseThrow().added().orElseThrow().term());
    assertTrue(row.progress().orElseThrow().removed().isEmpty());

    network.advanceTime(WAIT);
    assertEquals(row, inspect(window));
    assertArrayEquals(bytes, Files.readAllBytes(file));
    assertFalse(next.status().changingVoters());
    assertEquals(10L, next.submit(3L));
  }

  @Test
  void theFourthVoterCanBelongToSomeoneElse(@TempDir Path home) throws Exception {
    var window = prepare(home, route);
    var leader = ledger.awaitLeader().requireLeadership();
    ledger.startLearner("5");
    leader.addVoter("5", WAIT);
    var other = inspect(window);
    assertEquals(Finding.REVIEW_VOTERS, other.finding());
    assertEquals(List.of("1", "2", "3", "5"), other.current().orElseThrow().voters());

    leader.removeVoter("5", WAIT);
    ledger.startLearner("4");
    leader.addVoter("4", WAIT);
    var same = inspect(window);
    assertEquals(same.approval().during(), same.current().orElseThrow().voters());
    assertEquals(Finding.REVIEW_VOTERS, same.finding());
    assertTrue(same.progress().orElseThrow().added().isEmpty());
  }

  @Test
  void theSameNamesCanBelongToAnotherChange(@TempDir Path home) throws Exception {
    var window = prepare(home, route);
    var done = run(window, WAIT);
    assertEquals(Outcome.DONE, done.outcome());
    assertEquals(Finding.REMOVED, inspect(window).finding());

    var leader = ledger.awaitLeader().requireLeadership();
    ledger.startLearner("5");
    leader.addVoter("5", WAIT);
    assertEquals(Finding.REVIEW_VOTERS, inspect(window).finding());
    leader.removeVoter("5", WAIT);

    var row = inspect(window);
    assertEquals(done.approval().after(), row.current().orElseThrow().voters());
    assertTrue(
        row.current().orElseThrow().configurationIndex() > done.removed().orElseThrow().index());
    assertEquals(Finding.REVIEW_VOTERS, row.finding());
  }

  @Test
  void aSnapshotCanCoverTheReceipt(@TempDir Path home) throws Exception {
    var window = prepare(home, route);
    var done = run(window, WAIT);
    var leader = ledger.awaitLeader();
    leader.submit(7L);
    leader.saveSnapshot();

    var row = inspect(window);
    assertEquals(Finding.REVIEW_VOTERS, row.finding());
    assertEquals(done.approval().after(), row.current().orElseThrow().voters());
    assertEquals(leader.status().snapshotIndex(), row.current().orElseThrow().configurationIndex());
  }

  @Test
  void onlyTheOldLeaderTookASnapshot(@TempDir Path home) throws Exception {
    var c = ledger.awaitLeader();
    c.submit(7L);
    c.saveSnapshot();
    var window = prepare(home, route);
    assertEquals(Finding.ORIGINAL, inspect(window).finding());

    ledger.crash(c);
    var row = inspect(window);
    var before = row.approval().original();
    var after = row.current().orElseThrow();
    assertEquals(before.voters(), after.voters());
    assertTrue(before.configurationIndex() > after.configurationIndex());
    assertTrue(before.term() < after.term());
    assertEquals(Finding.REVIEW_VOTERS, row.finding());
  }

  @Test
  void aLocalTargetCanDisappear(@TempDir Path home) throws Exception {
    var window = prepare(home, route);
    var result = run(window, Duration.ofMillis(15));
    assertEquals(Outcome.UNKNOWN, result.outcome());
    var pending = inspect(window);
    assertEquals(Finding.CHANGING, pending.finding());
    var view = pending.current().orElseThrow();
    assertEquals(result.approval().during(), view.target().orElseThrow());
    assertEquals(result.approval().original().voters(), view.voters());

    ledger.crash(ledger.peer("3"));
    var row = inspect(window);
    assertEquals(Finding.REVIEW_ADD, row.finding());
    assertTrue(row.current().orElseThrow().stable());
    assertTrue(row.progress().orElseThrow().added().isEmpty());
  }

  @Test
  void anotherOperatorHasStartedADifferentLearner(@TempDir Path home) throws Exception {
    var window = prepare(home, route);
    var result = run(window, Duration.ofMillis(15));
    assertEquals(Outcome.UNKNOWN, result.outcome());
    ledger.crash(ledger.peer("3"));

    var next = ledger.awaitLeader().requireLeadership();
    ledger.startLearner("5");
    assertThrows(OutcomeUnknownException.class, () -> next.addVoter("5", Duration.ofMillis(1)));

    var row = inspect(window);
    assertEquals(Finding.REVIEW_VOTERS, row.finding());
    assertEquals(List.of("1", "2", "3", "5"), row.current().orElseThrow().target().orElseThrow());
    assertEquals(Stage.ADD, row.progress().orElseThrow().last().stage());
  }

  // At 80 ms C has written the joint entry for adding D. At 320 ms D leads and has written
  // the joint entry for removing C. The last receipt can still be missing after Raft finishes.
  private void joint(Path home, int millis, Stage stage, Finding later) throws Exception {
    var window = prepare(home, route);
    var result = run(window, Duration.ofMillis(millis));
    assertEquals(stage, result.stage());
    assertEquals(Outcome.UNKNOWN, result.outcome());
    var move = result.approval();
    var before = stage == Stage.ADD ? move.original().voters() : move.during();
    var after = stage == Stage.ADD ? move.during() : move.after();

    var joint = inspect(window);
    assertEquals(Finding.CHANGING, joint.finding());
    var view = joint.current().orElseThrow();
    assertEquals(before, view.oldVoters());
    assertEquals(after, view.voters());
    assertEquals(after, view.target().orElseThrow());

    var different = List.of("1", "2", "5");
    var other =
        new Membership(
            "ledger",
            view.term(),
            view.appliedIndex(),
            view.configurationIndex(),
            after,
            different,
            view.target());
    assertEquals(
        Finding.REVIEW_VOTERS, MoveReview.compare(move, joint.progress().orElseThrow(), other));

    network.advanceTime(WAIT);
    var row = inspect(window);
    assertEquals(later, row.finding());
    assertEquals(joint.progress(), row.progress());
    assertEquals(after, row.current().orElseThrow().voters());
    assertTrue(row.current().orElseThrow().stable());
    assertEquals(7L, ledger.awaitLeader().submit(7L));
  }

  @Test
  void restartDuringTheFirstJointChange(@TempDir Path home) throws Exception {
    joint(home, 80, Stage.ADD, Finding.REVIEW_ADD);
  }

  @Test
  void restartDuringTheSecondJointChange(@TempDir Path home) throws Exception {
    joint(home, 320, Stage.REMOVE, Finding.REVIEW_REMOVE);
  }

  @Test
  void anAdditionMustFollowTheLastEntry(@TempDir Path home) throws Exception {
    var leader = ledger.awaitLeader();
    leader.submit(7L);
    var window = prepare(home, route);
    assertEquals(Stage.ADD, run(window, Duration.ofMillis(15)).stage());
    var row = inspect(window);
    var move = row.approval();
    var history = row.progress().orElseThrow();
    var original = move.original();
    long applied = original.appliedIndex();
    long term = original.term();

    var tooEarly =
        new Membership(
            "ledger", term, applied - 1, 0, original.voters(), List.of(), Optional.empty());
    var joint =
        new Membership(
            "ledger",
            term,
            applied + 2,
            applied,
            move.during(),
            original.voters(),
            Optional.of(move.during()));
    var four =
        new Membership(
            "ledger", term, applied + 2, applied + 1, move.during(), List.of(), Optional.empty());
    for (var view : List.of(tooEarly, joint, four)) {
      assertEquals(Finding.REVIEW_VOTERS, MoveReview.compare(move, history, view));
    }
  }

  @Test
  void theNewLeaderOpensTheTermBeforeRemovingC(@TempDir Path home) throws Exception {
    var window = prepare(home, route);
    var result = run(window, Duration.ofMillis(320));
    assertEquals(Stage.REMOVE, result.stage());
    var row = inspect(window);
    var move = row.approval();
    var history = row.progress().orElseThrow();
    var added = history.added().orElseThrow();
    long term = added.term() + 1;
    long first = added.index() + 1;

    var oldTerm =
        new Membership(
            "ledger",
            added.term(),
            first,
            added.index(),
            move.during(),
            List.of(),
            Optional.empty());
    var joint =
        new Membership(
            "ledger",
            term,
            first + 2,
            first,
            move.after(),
            move.during(),
            Optional.of(move.after()));
    var three =
        new Membership(
            "ledger", term, first + 2, first + 1, move.after(), List.of(), Optional.empty());
    for (var view : List.of(oldTerm, joint, three)) {
      assertEquals(Finding.REVIEW_VOTERS, MoveReview.compare(move, history, view));
    }
  }

  private void restartLeader(Path home, int millis, Finding expected) throws Exception {
    var window = prepare(home, route);
    var result = run(window, Duration.ofMillis(millis));
    assertEquals(Outcome.UNKNOWN, result.outcome());
    var leader = ledger.awaitLeader();
    var status = leader.status();
    assertFalse(status.oldVoters().isEmpty());
    assertTrue(status.configurationIndex() > status.appliedIndex());

    var id = leader.localPeer();
    ledger.crash(leader);
    ledger.restart(id);
    var row = inspect(window);
    var current = row.current().orElseThrow();
    assertEquals(expected, row.finding());
    assertEquals(status.voters(), current.voters());
    assertTrue(current.stable());
    assertTrue(current.term() > status.term());
    assertEquals(result.stage(), row.progress().orElseThrow().last().stage());
    assertEquals(7L, ledger.awaitLeader().submit(7L));
  }

  @Test
  void loseCWithTheFirstJointEntryOnDisk(@TempDir Path home) throws Exception {
    restartLeader(home, 80, Finding.REVIEW_ADD);
  }

  @Test
  void loseDWithTheSecondJointEntryOnDisk(@TempDir Path home) throws Exception {
    restartLeader(home, 320, Finding.REVIEW_REMOVE);
  }

  @Test
  void oneStalledGroupAndOneBadJournalLeaveTheThirdReceiptIntact(@TempDir Path home)
      throws Exception {
    try (var inventory =
            Simulation.group("inventory").voters("1", "2", "3").seed(7).openOn(network, TOTAL);
        var receipts =
            Simulation.group("receipts").voters("1", "2", "3").seed(21).openOn(network, TOTAL)) {
      var stock = new Route("inventory", PEERS, inventory::awaitLeader);
      var printer = new Route("receipts", PEERS, receipts::awaitLeader);
      var window = prepare(home, route, stock, printer);
      var groups = Map.of("ledger", ledger, "inventory", inventory, "receipts", receipts);
      var result =
          window
              .run()
              .apply(
                  (slot, left) ->
                      Optional.ofNullable(groups.get(slot.approval().group()))
                          .orElseThrow()
                          .startLearner("4"),
                  () -> READY,
                  WAIT);
      var receipt = result.forGroup("receipts").attempt().orElseThrow().removed().orElseThrow();

      inventory.isolate("1");
      inventory.isolate("2");
      Files.delete(window.work().resolve("1"));

      long before = network.nowMillis();
      var rows =
          MoveReview.inspect(fleet(route, printer, stock), window.work(), window.reopen(), WAIT);
      assertTrue(network.nowMillis() - before < WAIT.toMillis());
      assertEquals(
          List.of(Finding.UNAVAILABLE, Finding.REVIEW_JOURNAL, Finding.REMOVED),
          rows.stream().map(MoveReview::finding).toList());
      assertTrue(rows.getFirst().progress().orElseThrow().removed().isPresent());
      assertTrue(rows.getFirst().current().isEmpty());
      assertTrue(rows.get(1).progress().isEmpty());

      var copy = rows.getLast().progress().orElseThrow().removed().orElseThrow();
      assertEquals(receipt.group(), copy.operation().group());
      assertEquals(receipt.index(), copy.index());
      assertEquals(7L, receipts.awaitLeader().submit(7L));
      assertEquals(9L, ledger.awaitLeader().submit(9L));
    }
  }

  @Test
  void anotherTicketCanHaveExactlyTheSamePlan(@TempDir Path home) throws Exception {
    var window = prepare(home, route);
    var saved = window.reopen();
    var other = home.resolve("later");
    var key = ApprovedPlan.save(other, 8, saved.plan(), saved.approvals());
    var later = ApprovedPlan.open(other, key);
    var before = ledger.trace();
    var rows = MoveReview.inspect(fleet(route), window.work(), later, WAIT);
    assertEquals(Finding.REVIEW_JOURNAL, rows.getFirst().finding());
    assertEquals(key, rows.getFirst().ticket());
    assertEquals(before, ledger.trace());
  }

  @Test
  void aChangedAssignmentNeedsReview(@TempDir Path home) throws Exception {
    var window = prepare(home, route);
    var changed = new Route("ledger", Map.of("a", "2", "b", "1", "c", "3"), ledger::awaitLeader);
    var before = ledger.trace();
    var row = MoveReview.inspect(fleet(changed), window.work(), window.reopen(), WAIT).getFirst();
    assertEquals(Finding.REVIEW_INVENTORY, row.finding());
    assertEquals(before, ledger.trace());
    assertTrue(row.current().isEmpty());
    assertTrue(row.progress().isPresent());
  }

  @Test
  void usingADiskChangesTheFreeCount(@TempDir Path home) throws Exception {
    var window = prepare(home, route);
    assertEquals(Outcome.DONE, run(window, WAIT).outcome());
    var saved = window.reopen();
    var hosts = new ArrayList<>(HOSTS);
    hosts.removeLast();
    hosts.add(new Host("d", "east", 2));

    var now = new RaftFleet(hosts, List.of(route), network::nowMillis);
    var row = MoveReview.inspect(now, window.work(), saved, WAIT).getFirst();
    assertEquals(Finding.REMOVED, row.finding());

    hosts.removeLast();
    hosts.add(new Host("d", "north", 2));
    var moved = new RaftFleet(hosts, List.of(route), network::nowMillis);
    var changed = MoveReview.inspect(moved, window.work(), saved, WAIT).getFirst();
    assertEquals(Finding.REVIEW_INVENTORY, changed.finding());
    assertEquals(row.progress(), changed.progress());
    assertTrue(changed.current().isEmpty());

    var missing = new RaftFleet(HOSTS.subList(1, HOSTS.size()), List.of(route), network::nowMillis);
    var absent = MoveReview.inspect(missing, window.work(), saved, WAIT).getFirst();
    assertEquals(Finding.REVIEW_INVENTORY, absent.finding());
  }

  @Test
  void aLeaderFromAnotherGroupCannotConfirmTheReceipt(@TempDir Path home) throws Exception {
    var window = prepare(home, route);
    try (var receipts = Simulation.group("receipts").voters("1", "2", "3").openOn(network, TOTAL)) {
      var wrong = new Route("ledger", PEERS, receipts::awaitLeader);
      var row = MoveReview.inspect(fleet(wrong), window.work(), window.reopen(), WAIT).getFirst();
      assertEquals(Finding.UNAVAILABLE, row.finding());
      assertTrue(row.current().isEmpty());
    }

    var old = ledger.awaitLeader();
    var closed = new Route("ledger", PEERS, time -> old);
    ledger.crash(old);
    var stale = MoveReview.inspect(fleet(closed), window.work(), window.reopen(), WAIT).getFirst();
    assertEquals(Finding.UNAVAILABLE, stale.finding());
    assertEquals(Finding.ORIGINAL, inspect(window).finding());
  }

  @Test
  void leaderDiscoveryCanUseUpTheDeadline(@TempDir Path home) throws Exception {
    var window = prepare(home, route);
    var leader = ledger.awaitLeader();
    var slow =
        new Route(
            "ledger",
            PEERS,
            time -> {
              network.advanceTime(time);
              return leader;
            });

    long before = network.nowMillis();
    var row = MoveReview.inspect(fleet(slow), window.work(), window.reopen(), WAIT).getFirst();
    assertEquals(WAIT.toMillis(), network.nowMillis() - before);
    assertEquals(Finding.UNAVAILABLE, row.finding());
    assertTrue(row.current().isEmpty());
    assertTrue(row.progress().isPresent());
  }

  @Test
  void theSameIndexCanNameAnotherEntry(@TempDir Path home) throws Exception {
    var first = ledger.awaitLeader();
    first.requireLeadership().transferTo("2", WAIT);
    var window = prepare(home, route);
    var row = inspect(window);
    var move = row.approval();
    var history = row.progress().orElseThrow();
    var original = move.original();
    long term = original.term();
    long index = original.appliedIndex();
    var voters = original.voters();
    assertTrue(term > 1);

    var earlier = new Membership("ledger", term - 1, index, 0, voters, List.of(), Optional.empty());
    var other = new Membership("inventory", term, index, 0, voters, List.of(), Optional.empty());
    var stranger =
        new Membership(
            "ledger", term, index, 0, List.of("1", "2", "5"), List.of(), Optional.empty());
    var pending =
        new Membership("ledger", term, index, 0, voters, List.of(), Optional.of(move.during()));
    for (var view : List.of(earlier, other, stranger, pending)) {
      assertEquals(Finding.REVIEW_VOTERS, MoveReview.compare(move, history, view));
    }

    var reversed =
        new Membership("ledger", term, index, 0, voters.reversed(), List.of(), Optional.empty());
    assertEquals(Finding.ORIGINAL, MoveReview.compare(move, history, reversed));
  }

  @Test
  void saveTheLastMillisecondForTheLedger(@TempDir Path home) throws Exception {
    try (var inventory =
        Simulation.group("inventory").voters("1", "2", "3").openOn(network, TOTAL)) {
      var stock = new Route("inventory", PEERS, inventory::awaitLeader);
      var window = prepare(home, stock, route);
      var rows =
          MoveReview.inspect(
              fleet(stock, route), window.work(), window.reopen(), Duration.ofMillis(1));
      assertEquals("inventory", rows.getFirst().approval().group());
      assertEquals(Finding.UNAVAILABLE, rows.getFirst().finding());
      assertTrue(rows.getFirst().progress().isEmpty());
      assertEquals("ledger", rows.getLast().progress().orElseThrow().last().group());
    }
  }

  @Test
  void interruptionStopsBeforeLeaderDiscovery(@TempDir Path home) throws Exception {
    var window = prepare(home, route);
    var saved = window.reopen();
    var before = ledger.trace();
    try {
      Thread.currentThread().interrupt();
      assertThrows(
          InterruptedException.class,
          () -> MoveReview.inspect(fleet(route), window.work(), saved, WAIT));
    } finally {
      assertTrue(Thread.interrupted());
    }

    assertEquals(before, ledger.trace());
    assertEquals(Finding.ORIGINAL, inspect(window).finding());
  }
}
