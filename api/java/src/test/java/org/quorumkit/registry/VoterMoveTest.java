package org.quorumkit.registry;

import static org.junit.jupiter.api.Assertions.assertDoesNotThrow;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertSame;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.io.IOException;
import java.nio.file.Path;
import java.time.Duration;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.CompletionStage;
import java.util.concurrent.Executors;
import java.util.concurrent.Future;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.function.Supplier;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.AfterEach;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.Timeout;
import org.junit.jupiter.api.io.TempDir;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.raft.Raft;
import org.quorumkit.raft.Replica;
import org.quorumkit.raft.Simulation;
import org.quorumkit.raft.Transport;
import org.quorumkit.registry.Placement.Host;
import org.quorumkit.registry.Placement.Report;
import org.quorumkit.registry.RaftFleet.Route;
import org.quorumkit.registry.SpareSlots.Conditions;
import org.quorumkit.registry.SpareSlots.Held;
import org.quorumkit.registry.SpareSlots.Spare;
import org.quorumkit.registry.VoterMove.Outcome;
import org.quorumkit.registry.VoterMove.Stage;

/// D can get a vote and C can keep its vote. What can the operator tell from the report?
@NullMarked
@Timeout(15)
final class VoterMoveTest {
  private static final Duration WAIT = Duration.ofSeconds(5);
  private static final List<Host> HOSTS =
      List.of(
          new Host("a", "west", 0),
          new Host("b", "north", 0),
          new Host("c", "east", 0),
          new Host("d", "east", 1));
  private static final Conditions READY = new Conditions(Set.of("a", "b", "c", "d"), List.of());
  private static final Conditions OUTAGE =
      new Conditions(
          Set.of("a", "b", "d"),
          List.of(
              new Report("a", "c", Duration.ZERO, Duration.ofMinutes(1)),
              new Report("b", "c", Duration.ZERO, Duration.ofMinutes(1))));

  private final Simulation<Long, Long, Long> ledger =
      Simulation.group("ledger")
          .voters("1", "2", "3")
          .seed(1)
          .open(StateMachine.returningNewState(0L, Codec.int64(), Long::sum));
  private final Route route =
      new Route("ledger", Map.of("a", "1", "b", "2", "c", "3"), ledger::awaitLeader);
  private final RaftFleet fleet = new RaftFleet(HOSTS, List.of(route), ledger::nowMillis);
  private final SpareSlots slots = new SpareSlots(fleet, List.of(new Spare("ledger", "d", "4")));

  @AfterEach
  void close() {
    ledger.close();
  }

  private Approval drain() throws InterruptedException {
    return fleet.inspect("c", WAIT).drain("sunday").approve("ledger", "4", 1);
  }

  private Replica<?, ?, ?> start(Held held, Duration left) {
    assertTrue(left.isPositive());
    assertTrue(left.compareTo(WAIT) < 0);
    return ledger.startLearner(held.approval().learner());
  }

  @Test
  void giveDTheLogAndBothReceipts() throws InterruptedException {
    var plan = drain();
    assertEquals(7L, ledger.awaitLeader().submit(7L));
    var move = new VoterMove(slots, plan);
    var done = move.apply(this::start, () -> READY, WAIT);

    assertEquals(Outcome.DONE, done.outcome());
    assertEquals(plan, done.approval());
    assertEquals(
        List.of(
            Stage.RESERVE,
            Stage.START,
            Stage.ADD,
            Stage.WAIT_FOR_LEARNER,
            Stage.CHECK_FOUR,
            Stage.REMOVE,
            Stage.CHECK_THREE),
        done.completed());
    assertEquals(3, done.views().size());
    assertEquals(3, done.conditions().size());
    assertEquals(plan.during(), done.views().get(1).voters());
    assertEquals(plan.after(), done.views().getLast().voters());
    assertEquals(4, done.added().orElseThrow().index());
    assertEquals(6, done.removed().orElseThrow().index());
    assertEquals(7L, ledger.peer("4").readAtLeast(done.removed().orElseThrow(), WAIT));
    assertEquals(8L, ledger.awaitLeader().submit(1L));
    assertThrows(UnsupportedOperationException.class, done.views()::clear);
    assertThrows(UnsupportedOperationException.class, done.conditions()::clear);

    long now = ledger.nowMillis();
    assertSame(done, move.apply(this::start, () -> OUTAGE, WAIT));
    assertEquals(now, ledger.nowMillis());
  }

  @Test
  void handTheLedgerToDBeforeRemovingTheLeader() throws InterruptedException {
    ledger.awaitLeader().requireLeadership().transferTo("3", WAIT);

    var plan = drain();
    assertEquals("3", ledger.awaitLeader().localPeer());
    var done = new VoterMove(slots, plan).apply(this::start, () -> READY, WAIT);

    assertEquals(Outcome.DONE, done.outcome());
    assertEquals("4", ledger.awaitLeader().localPeer());
    assertEquals(List.of(Stage.values()), done.completed());
    assertEquals(4, done.views().size());
    var before = done.views().get(1);
    var after = done.views().get(2);
    assertEquals(before.configurationIndex(), after.configurationIndex());
    assertEquals(plan.during(), after.voters());
    assertTrue(before.term() < after.term());
    assertEquals(before.term(), done.added().orElseThrow().term());
    assertEquals(after.term(), done.removed().orElseThrow().term());
    assertEquals(plan.after(), done.views().getLast().voters());
  }

  @Test
  void bothSurvivorsCanReplaceAnOfflineVoter() throws InterruptedException {
    ledger.crash(ledger.peer("3"));
    var plan = fleet.inspect("c", WAIT).repair("lunch", OUTAGE.reports());
    var strict = new VoterMove(slots, plan.approve("ledger", "4", 1));
    var blocked = strict.apply(this::start, () -> OUTAGE, WAIT);
    assertEquals(Stage.RESERVE, blocked.stage());
    assertTrue(blocked.completed().isEmpty());
    assertEquals(plan.forGroup("ledger").membership().orElseThrow(), blocked.views().getFirst());
    assertEquals(Outcome.BLOCKED, blocked.outcome());
    assertThrows(IllegalArgumentException.class, () -> ledger.peer("4"));

    var repair = new VoterMove(slots, plan.approve("ledger", "4", 0));
    var done = repair.apply(this::start, () -> OUTAGE, WAIT);
    assertEquals(Outcome.DONE, done.outcome());
    assertEquals(List.of("1", "2", "4"), done.views().getLast().voters());
    assertEquals(1L, ledger.awaitLeader().submit(1L));
  }

  @Test
  void aProbeReplyDuringStartupStopsTheRepair() throws InterruptedException {
    ledger.crash(ledger.peer("3"));
    var plan = fleet.inspect("c", WAIT).repair("lunch", OUTAGE.reports()).approve("ledger", "4", 0);
    var calls = new AtomicInteger();
    var done =
        new VoterMove(slots, plan)
            .apply(this::start, () -> calls.getAndIncrement() == 0 ? OUTAGE : READY, WAIT);

    assertEquals(Outcome.BLOCKED, done.outcome());
    assertEquals(Stage.ADD, done.stage());
    assertEquals(List.of(OUTAGE, READY), done.conditions());
    assertTrue(done.added().isEmpty());
    assertTrue(ledger.peer("4").status().voters().isEmpty());
  }

  @Test
  void aSecondFailureWouldLeaveTooFewVotes() throws InterruptedException {
    var plan = drain();
    var calls = new AtomicInteger();
    var done =
        new VoterMove(slots, plan)
            .apply(this::start, () -> calls.incrementAndGet() == 3 ? OUTAGE : READY, WAIT);

    assertEquals(Outcome.BLOCKED, done.outcome());
    assertEquals("not enough votes during the move", done.reason());
    assertEquals(OUTAGE, done.conditions().getLast());
    assertTrue(done.added().isPresent());
    assertTrue(done.removed().isEmpty());
    assertEquals(
        plan.during(), ledger.awaitLeader().requireLeadership().readMembership(WAIT).voters());
  }

  @Test
  void checkPolicyAgainOnTheNewLeader() throws InterruptedException {
    ledger.awaitLeader().requireLeadership().transferTo("3", WAIT);
    var plan = drain();
    var done =
        new VoterMove(slots, plan)
            .apply(
                this::start,
                () -> ledger.awaitLeader().localPeer().equals("4") ? OUTAGE : READY,
                WAIT);

    assertEquals(Outcome.BLOCKED, done.outcome());
    assertEquals(Stage.REMOVE, done.stage());
    assertEquals("4", ledger.awaitLeader().localPeer());
    assertEquals(List.of(READY, READY, READY, OUTAGE), done.conditions());
    assertEquals(plan.during(), ledger.awaitLeader().status().voters());
  }

  private void changeAndRestore() throws InterruptedException {
    var leader = ledger.awaitLeader().requireLeadership();
    ledger.startLearner("5");
    leader.addVoter("5", WAIT);
    leader.removeVoter("5", WAIT);
  }

  @Test
  void anEditDuringStartupExpiresTheApproval() throws InterruptedException {
    var plan = drain();
    var done =
        new VoterMove(slots, plan)
            .apply(
                (held, left) -> {
                  var d = start(held, left);
                  changeAndRestore();
                  return d;
                },
                () -> READY,
                WAIT);

    assertEquals(Outcome.BLOCKED, done.outcome());
    assertEquals(Stage.ADD, done.stage());
    assertTrue(done.added().isEmpty());
    var current = ledger.awaitLeader().requireLeadership().readMembership(WAIT);
    assertEquals(plan.original().voters(), current.voters());
    assertEquals(plan.original().term(), current.term());
    assertTrue(current.configurationIndex() > plan.original().configurationIndex());
  }

  // The first two checks cover the disk reservation and promotion. Race the next check with
  // another operator, a delay or an interruption.
  private static Supplier<Conditions> afterPromotion(Runnable action) {
    var count = new AtomicInteger();
    return () -> {
      if (count.incrementAndGet() == 3) {
        action.run();
      }

      return READY;
    };
  }

  @Test
  void anEditAfterTheFourVoterReadStopsRemoval() throws InterruptedException {
    var plan = drain();
    var race = afterPromotion(() -> assertDoesNotThrow(this::changeAndRestore));
    var done = new VoterMove(slots, plan).apply(this::start, race, WAIT);

    assertEquals(Outcome.BLOCKED, done.outcome());
    assertEquals(Stage.REMOVE, done.stage());
    assertTrue(done.removed().isEmpty());
    var current = ledger.awaitLeader().requireLeadership().readMembership(WAIT);
    assertEquals(plan.during(), current.voters());
    assertEquals(done.added().orElseThrow().index() + 4, current.configurationIndex());
  }

  @Test
  void checkTheAdditionReceiptAgainAfterHandoff() throws InterruptedException {
    ledger.awaitLeader().requireLeadership().transferTo("3", WAIT);
    var plan = drain();
    var race = afterPromotion(() -> assertDoesNotThrow(this::changeAndRestore));
    var done = new VoterMove(slots, plan).apply(this::start, race, WAIT);

    assertEquals(Outcome.BLOCKED, done.outcome());
    assertEquals(Stage.RECHECK_FOUR, done.stage());
    assertEquals(Stage.TRANSFER, done.completed().getLast());
    assertTrue(done.removed().isEmpty());
    var current = done.views().getLast();
    assertEquals(plan.during(), current.voters());
    assertEquals(done.added().orElseThrow().index() + 4, current.configurationIndex());
  }

  @Test
  void aRestartedLearnerCannotAnswerOnItsOldHandle() throws InterruptedException {
    var plan = drain();
    var count = new AtomicInteger();
    var done =
        new VoterMove(slots, plan)
            .apply(
                this::start,
                () -> {
                  if (count.incrementAndGet() == 2) {
                    ledger.crash(ledger.peer("4"));
                    ledger.restart("4");
                  }

                  return READY;
                },
                WAIT);

    assertEquals(Stage.WAIT_FOR_LEARNER, done.stage());
    assertEquals(Outcome.FAILED, done.outcome());
    assertTrue(done.removed().isEmpty());
    var receipt = done.added().orElseThrow();
    assertEquals(0L, ledger.peer("4").readAtLeast(receipt, WAIT));
    assertEquals(
        plan.during(), ledger.awaitLeader().requireLeadership().readMembership(WAIT).voters());
  }

  @Test
  void aSecondOperatorCannotStartTheLearner() throws InterruptedException {
    var plan = drain();
    var move = new VoterMove(slots, plan);
    var other = new VoterMove(slots, plan);
    var done =
        move.apply(
            (held, left) -> {
              assertThrows(
                  IllegalStateException.class, () -> move.apply(this::start, () -> READY, WAIT));
              var refused = other.apply(this::start, () -> READY, WAIT);
              assertEquals(Outcome.BLOCKED, refused.outcome());
              assertEquals(Stage.RESERVE, refused.stage());
              return start(held, left);
            },
            () -> READY,
            WAIT);

    assertEquals(Outcome.DONE, done.outcome());
    assertSame(done, move.report().orElseThrow());
  }

  @Test
  void theLearnerMustUseTheApprovedId() throws InterruptedException {
    var move = new VoterMove(slots, drain());
    var done = move.apply((held, left) -> ledger.startLearner("5"), () -> READY, WAIT);

    assertEquals(Outcome.BLOCKED, done.outcome());
    assertEquals(Stage.START, done.stage());
    assertTrue(ledger.peer("5").status().voters().isEmpty());
    assertFalse(ledger.awaitLeader().status().changingVoters());
  }

  @Test
  void aDifferentGroupAlsoHasAnEmptyPeerFour() throws InterruptedException {
    var names = StateMachine.returningNewState("Dave", Codec.utf8(), (old, name) -> name);
    try (var other = Simulation.group("permits").voters("1").open(names)) {
      var move = new VoterMove(slots, drain());
      var done = move.apply((held, left) -> other.startLearner("4"), () -> READY, WAIT);

      assertEquals(Outcome.BLOCKED, done.outcome());
      assertEquals(Stage.START, done.stage());
      assertFalse(ledger.awaitLeader().status().changingVoters());
      assertEquals("Steve", other.awaitLeader().submit("Steve"));
    }
  }

  @Test
  void theSameGroupNameAndPeerIdCanHideAnOldDisk() throws InterruptedException {
    var names = StateMachine.returningNewState("Dave", Codec.utf8(), (old, name) -> name);
    try (var old = Simulation.group("ledger").voters("4").open(names)) {
      var move = new VoterMove(slots, drain());
      var done = move.apply((held, left) -> old.peer("4"), () -> READY, WAIT);

      assertEquals(Outcome.BLOCKED, done.outcome());
      assertEquals(Stage.START, done.stage());
      assertFalse(ledger.awaitLeader().status().changingVoters());
    }
  }

  @Test
  void chargeStartupToTheOriginalDeadline() throws InterruptedException {
    var move = new VoterMove(slots, drain());
    long now = ledger.nowMillis();
    var done =
        move.apply(
            (held, left) -> {
              var d = start(held, left);
              ledger.advanceTime(left);
              return d;
            },
            () -> READY,
            WAIT);

    assertEquals(Outcome.TIMED_OUT, done.outcome());
    assertEquals(WAIT.toMillis(), ledger.nowMillis() - now);
    assertTrue(done.added().isEmpty());
    assertTrue(ledger.peer("4").status().voters().isEmpty());
    assertFalse(ledger.awaitLeader().status().changingVoters());
  }

  @Test
  void theAdditionCanCommitAfterTheDeadline() throws InterruptedException {
    var plan = drain();
    var move = new VoterMove(slots, plan);
    var done =
        move.apply(
            (held, left) -> {
              var d = start(held, left);
              ledger.advanceTime(left.minusMillis(1));
              return d;
            },
            () -> READY,
            WAIT);

    assertEquals(Outcome.UNKNOWN, done.outcome());
    assertEquals(Stage.ADD, done.stage());
    assertEquals(List.of(Stage.RESERVE, Stage.START), done.completed());
    assertTrue(done.added().isEmpty());
    assertTrue(ledger.awaitLeader().status().changingVoters());
    ledger.advanceTime(Duration.ofSeconds(1));
    assertSame(done, move.apply(this::start, () -> READY, WAIT));
    assertEquals(
        plan.during(), ledger.awaitLeader().requireLeadership().readMembership(WAIT).voters());
  }

  private void leaveOneMillisecond(Approval plan, Stage expected) throws InterruptedException {
    long end = ledger.nowMillis() + WAIT.toMillis();
    var slow =
        afterPromotion(() -> ledger.advanceTime(Duration.ofMillis(end - ledger.nowMillis() - 1)));
    var done = new VoterMove(slots, plan).apply(this::start, slow, WAIT);

    assertEquals(end, ledger.nowMillis());
    assertEquals(Outcome.UNKNOWN, done.outcome());
    assertEquals(expected, done.stage());
    assertTrue(done.added().isPresent());
    assertTrue(done.removed().isEmpty());

    ledger.advanceTime(Duration.ofSeconds(1));
  }

  @Test
  void aHandoffCanFinishAfterTheDeadline() throws InterruptedException {
    ledger.awaitLeader().requireLeadership().transferTo("3", WAIT);
    var plan = drain();
    leaveOneMillisecond(plan, Stage.TRANSFER);

    assertEquals("4", ledger.awaitLeader().localPeer());
    assertEquals(
        plan.during(), ledger.awaitLeader().requireLeadership().readMembership(WAIT).voters());
  }

  // D can win with A and B. Keep C from hearing that D won until we stop C.
  private record NoContactWithC(Transport link) implements Transport {
    @Override
    public Registration bind(String group, String peer, Receiver receiver) {
      return link.bind(group, peer, receiver);
    }

    @Override
    public CompletionStage<byte[]> send(String group, String from, String to, byte[] request) {
      return to.equals("3") ? new CompletableFuture<>() : link.send(group, from, to, request);
    }
  }

  @Test
  @Timeout(30)
  void theOldLeaderStopsBeforeItSeesTheNewOne(@TempDir Path home) throws Exception {
    var bus = new LocalRoutes();
    var group = Raft.group("ledger");
    var sum = StateMachine.returningNewState(0L, Codec.int64(), Long::sum);
    var first =
        group.localPeer("1").directory(home.resolve("a")).transport(bus.link("ledger", "1"));
    var second =
        group.localPeer("2").directory(home.resolve("b")).transport(bus.link("ledger", "2"));
    var third =
        group.localPeer("3").directory(home.resolve("c")).transport(bus.link("ledger", "3"));
    var fourth =
        group
            .localPeer("4")
            .directory(home.resolve("d"))
            .transport(new NoContactWithC(bus.link("ledger", "4")));

    try (var a = first.joinAsLearner().open(sum);
        var b = second.joinAsLearner().open(sum);
        var d = fourth.joinAsLearner().open(sum);
        var callers = Executors.newVirtualThreadPerTaskExecutor()) {
      Future<VoterMove.Report> result;
      try (var c = third.bootstrap("3").open(sum)) {
        var leader = c.awaitLeadership(WAIT);
        leader.addVoter("1", WAIT);
        leader.addVoter("2", WAIT);
        assertEquals(7L, leader.submit(7L));

        var live = new Route("ledger", Map.of("a", "1", "b", "2", "c", "3"), time -> c);
        var planner = new RaftFleet(HOSTS, List.of(live), () -> System.nanoTime() / 1_000_000);
        var book = new SpareSlots(planner, List.of(new Spare("ledger", "d", "4")));
        var plan = planner.inspect("c", WAIT).drain("sunday").approve("ledger", "4", 1);
        var move = new VoterMove(book, plan);
        result = callers.submit(() -> move.apply((slot, left) -> d, () -> READY, WAIT));
        d.awaitLeadership(WAIT);
      }

      var done = result.get();
      assertEquals(Stage.TRANSFER, done.stage());
      assertEquals(Outcome.UNKNOWN, done.outcome());
      assertTrue(done.removed().isEmpty());

      var next = d.requireLeadership();
      var four = next.readMembership(WAIT);
      assertEquals(done.approval().during(), four.voters());
      assertEquals(done.added().orElseThrow().index(), four.configurationIndex());
      var update = next.submitWithPosition(2L);
      assertEquals(9L, a.readAtLeast(update.position(), WAIT));
      assertEquals(9L, b.readAtLeast(update.position(), WAIT));
    }
  }

  @Test
  void theRemovalCanCommitAfterTheDeadline() throws InterruptedException {
    var plan = drain();
    leaveOneMillisecond(plan, Stage.REMOVE);

    assertEquals(
        plan.after(), ledger.awaitLeader().requireLeadership().readMembership(WAIT).voters());
  }

  @Test
  void keepTheFirstReceiptOnInterruption() throws InterruptedException {
    var plan = drain();
    var move = new VoterMove(slots, plan);
    var stop = afterPromotion(() -> Thread.currentThread().interrupt());
    try {
      assertThrows(InterruptedException.class, () -> move.apply(this::start, stop, WAIT));
    } finally {
      assertTrue(Thread.interrupted());
    }

    var stopped = move.report().orElseThrow();
    assertEquals(Outcome.INTERRUPTED, stopped.outcome());
    assertTrue(stopped.added().isPresent());
    assertTrue(stopped.removed().isEmpty());
    assertEquals(plan.during(), ledger.awaitLeader().status().voters());
  }

  @Test
  void aFailedStartNeedsReviewBeforeAnyoneTriesAgain() throws InterruptedException {
    var plan = drain();
    var move = new VoterMove(slots, plan);
    var failed =
        move.apply(
            (held, left) -> {
              throw new IOException("check the disk");
            },
            () -> READY,
            WAIT);
    assertEquals(Stage.START, failed.stage());
    assertEquals(Outcome.FAILED, failed.outcome());
    assertTrue(failed.reason().contains("check the disk"));

    var retry = new VoterMove(slots, plan).apply(this::start, () -> READY, WAIT);
    assertEquals(Outcome.BLOCKED, retry.outcome());
    assertThrows(IllegalArgumentException.class, () -> ledger.peer("4"));
  }
}
