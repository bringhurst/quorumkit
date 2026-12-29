package org.quorumkit.registry;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.io.ByteArrayOutputStream;
import java.io.DataOutputStream;
import java.io.IOException;
import java.nio.file.FileAlreadyExistsException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardOpenOption;
import java.security.MessageDigest;
import java.time.Duration;
import java.util.Arrays;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.atomic.AtomicReference;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.AfterEach;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.Timeout;
import org.junit.jupiter.api.io.TempDir;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.raft.CommitPosition;
import org.quorumkit.raft.SimulatedNetwork;
import org.quorumkit.raft.Simulation;
import org.quorumkit.registry.Placement.Host;
import org.quorumkit.registry.RaftFleet.Route;
import org.quorumkit.registry.SpareSlots.Conditions;
import org.quorumkit.registry.SpareSlots.Spare;
import org.quorumkit.registry.VoterMove.Outcome;
import org.quorumkit.registry.VoterMove.Stage;

/// Which call could have reached the leader when Alice lost power?
@NullMarked
@Timeout(20)
final class MoveJournalTest {
  private static final Duration WAIT = Duration.ofSeconds(6);
  private static final Conditions READY = new Conditions(Set.of("a", "b", "c", "d"), List.of());
  private static final StateMachine<Long, Long, Long> TOTAL =
      StateMachine.returningNewState(0L, Codec.int64(), Long::sum);
  private static final Map<String, String> PEERS = Map.of("a", "1", "b", "2", "c", "3");
  private static final List<Host> HOSTS =
      List.of(
          new Host("a", "west", 0),
          new Host("b", "north", 0),
          new Host("c", "east", 0),
          new Host("d", "east", 2));

  private final SimulatedNetwork network = new SimulatedNetwork();
  private final Simulation<Long, Long, Long> ledger =
      Simulation.group("ledger").voters("1", "2", "3").seed(42).openOn(network, TOTAL);
  private final Simulation<Long, Long, Long> stock =
      Simulation.group("stock").voters("1", "2", "3").seed(1).openOn(network, TOTAL);
  private final RaftFleet fleet =
      new RaftFleet(
          HOSTS,
          List.of(
              new Route("ledger", PEERS, ledger::awaitLeader),
              new Route("stock", PEERS, stock::awaitLeader)),
          network::nowMillis);
  private final SpareSlots slots =
      new SpareSlots(fleet, List.of(new Spare("ledger", "d", "4"), new Spare("stock", "d", "4")));

  @AfterEach
  void close() {
    stock.close();
    ledger.close();
  }

  private ApprovedPlan approve(Path file, long generation, String... groups) throws Exception {
    var plan = fleet.inspect("c", WAIT).drain("sunday");
    var selected = Arrays.stream(groups).map(group -> plan.approve(group, "4", 1)).toList();
    var key = ApprovedPlan.save(file, generation, plan, selected);
    return ApprovedPlan.open(file, key);
  }

  private static void checkReceipt(
      ApprovedPlan saved, Stage stage, CommitPosition actual, MoveJournal.Receipt copy) {
    assertEquals(saved.operation(actual.group(), stage), copy.operation());
    assertEquals(actual.term(), copy.term());
    assertEquals(actual.index(), copy.index());
  }

  @Test
  void theTwoGroupsCanBothPromotePeerFour(@TempDir Path home) throws Exception {
    var saved = approve(home.resolve("plan"), 7, "stock", "ledger");
    var work = home.resolve("work");
    var run = MoveJournal.start(work, saved, slots);
    assertThrows(FileAlreadyExistsException.class, () -> MoveJournal.start(work, saved, slots));

    var report =
        run.apply(
            (held, time) -> {
              var name = held.approval().group();
              var before = MoveJournal.read(work, saved, name);
              assertEquals(saved.operation(name, Stage.START), before.last());
              assertTrue(before.added().isEmpty());
              return (name.equals("ledger") ? ledger : stock).startLearner("4");
            },
            () -> READY,
            WAIT);

    long before = network.nowMillis();
    for (var group : report.groups()) {
      var result = group.attempt().orElseThrow();
      assertEquals(Outcome.DONE, result.outcome());
      var progress = MoveJournal.read(work, saved, group.group());
      assertEquals(saved.operation(group.group(), Stage.CHECK_THREE), progress.last());
      assertEquals(result.completed(), progress.entered());
      assertEquals(group.group().equals("ledger"), progress.entered().contains(Stage.TRANSFER));
      checkReceipt(saved, Stage.ADD, result.added().orElseThrow(), progress.added().orElseThrow());
      checkReceipt(
          saved, Stage.REMOVE, result.removed().orElseThrow(), progress.removed().orElseThrow());
    }

    assertEquals(before, network.nowMillis());
    assertThrows(IOException.class, () -> MoveJournal.read(work, saved, "missing"));

    Files.delete(work.resolve("1"));
    Files.copy(work.resolve("0"), work.resolve("1"));
    assertThrows(IOException.class, () -> MoveJournal.read(work, saved, "stock"));
  }

  @Test
  void aLateAdditionHasNoSavedReceipt(@TempDir Path home) throws Exception {
    var saved = approve(home.resolve("plan"), 7, "ledger");
    var work = home.resolve("work");
    var run = MoveJournal.start(work, saved, slots);
    var report =
        run.apply(
            (held, time) -> {
              var learner = ledger.startLearner("4");
              network.advanceTime(time.minusMillis(1));
              return learner;
            },
            () -> READY,
            WAIT);

    assertEquals(Outcome.UNKNOWN, report.forGroup("ledger").attempt().orElseThrow().outcome());
    network.advanceTime(Duration.ofSeconds(1));
    var four = ledger.awaitLeader().requireLeadership().readMembership(WAIT);
    assertEquals(List.of("1", "2", "3", "4"), four.voters());

    var progress = MoveJournal.read(work, saved, "ledger");
    assertEquals(saved.operation("ledger", Stage.ADD), progress.last());
    assertTrue(progress.added().isEmpty());
    assertTrue(progress.removed().isEmpty());
    assertThrows(IOException.class, () -> MoveJournal.read(work, saved, "stock"));
  }

  @Test
  void checkTheWholeTicketAndEachName(@TempDir Path home) throws Exception {
    var saved = approve(home.resolve("plan"), 7, "ledger");
    var generation = approve(home.resolve("later"), 8, "ledger");
    var other = approve(home.resolve("also"), 7, "ledger", "stock");
    var work = home.resolve("work");
    MoveJournal.start(work, saved, slots);

    assertEquals(Stage.RESERVE, MoveJournal.read(work, saved, "ledger").last().stage());
    assertThrows(IOException.class, () -> MoveJournal.read(work, generation, "ledger"));
    assertThrows(IOException.class, () -> MoveJournal.read(work, other, "ledger"));

    var alias = Files.createSymbolicLink(home.resolve("alias"), work);
    assertThrows(IOException.class, () -> MoveJournal.read(alias, saved, "ledger"));
    var file = work.resolve("0");
    var good = Files.move(file, home.resolve("good"));
    Files.createSymbolicLink(file, good);
    assertThrows(IOException.class, () -> MoveJournal.read(work, saved, "ledger"));
    Files.delete(file);
    Files.write(file, new byte[1025]);
    assertThrows(IOException.class, () -> MoveJournal.read(work, saved, "ledger"));
  }

  @Test
  void checkEveryCutThroughTheHandoff(@TempDir Path home) throws Exception {
    var saved = approve(home.resolve("plan"), 7, "ledger");
    var work = home.resolve("work");
    var run = MoveJournal.start(work, saved, slots);
    var result = run.apply((held, time) -> ledger.startLearner("4"), () -> READY, WAIT);
    var attempt = result.forGroup("ledger").attempt().orElseThrow();
    assertEquals(List.of(Stage.values()), attempt.completed());

    var file = work.resolve("0");
    var bytes = Files.readAllBytes(file);
    var stages = attempt.completed();
    for (int i = stages.size(); i > 0; i--) {
      var prefix = stages.subList(0, i);
      var progress = MoveJournal.read(work, saved, "ledger");
      assertEquals(prefix, progress.entered());
      assertEquals(prefix.contains(Stage.WAIT_FOR_LEARNER), progress.added().isPresent());
      assertEquals(prefix.contains(Stage.CHECK_THREE), progress.removed().isPresent());

      long end = Files.size(file);
      long start = i == 1 ? 0 : end - (2 + prefix.getLast().name().length() + 16 + 64);
      for (long cut = end - 1; cut > start; cut--) {
        Files.write(file, Arrays.copyOf(bytes, Math.toIntExact(cut)));
        assertThrows(IOException.class, () -> MoveJournal.read(work, saved, "ledger"));
      }

      Files.write(file, Arrays.copyOf(bytes, Math.toIntExact(start)));
    }

    assertThrows(IOException.class, () -> MoveJournal.read(work, saved, "ledger"));
    for (int i = 0; i < bytes.length; i++) {
      var damaged = bytes.clone();
      damaged[i] ^= 1;
      Files.write(file, damaged);
      assertThrows(IOException.class, () -> MoveJournal.read(work, saved, "ledger"));
    }
  }

  // Give a bad row a good checksum. The reader still has to check the step and both positions.
  private static byte[] append(byte[] prefix, Stage next, long term, long index) throws Exception {
    var bytes = new ByteArrayOutputStream();
    try (var out = new DataOutputStream(bytes)) {
      out.write(prefix);
      out.writeUTF(next.name());
      out.writeLong(term);
      out.writeLong(index);
      out.write(MessageDigest.getInstance("SHA3-512").digest(bytes.toByteArray()));
    }

    return bytes.toByteArray();
  }

  @Test
  void theOrderOfTheStepsAndReceiptsMatters(@TempDir Path home) throws Exception {
    var saved = approve(home.resolve("plan"), 7, "ledger");
    var work = home.resolve("work");
    MoveJournal.start(work, saved, slots);
    var file = work.resolve("0");
    var initial = Files.readAllBytes(file);
    var start = append(initial, Stage.START, 0, 0);
    var add = append(start, Stage.ADD, 0, 0);
    var wait = append(add, Stage.WAIT_FOR_LEARNER, 1, 3);
    var four = append(wait, Stage.CHECK_FOUR, 0, 0);
    var remove = append(four, Stage.REMOVE, 0, 0);
    var transfer = append(four, Stage.TRANSFER, 0, 0);
    var recheck = append(transfer, Stage.RECHECK_FOUR, 0, 0);
    var handedOff = append(recheck, Stage.REMOVE, 0, 0);
    Files.write(file, append(handedOff, Stage.CHECK_THREE, 2, 6));
    assertEquals(6, MoveJournal.read(work, saved, "ledger").removed().orElseThrow().index());

    Files.write(file, append(remove, Stage.CHECK_THREE, 1, 5));
    assertEquals(5, MoveJournal.read(work, saved, "ledger").removed().orElseThrow().index());

    for (var invalid :
        List.of(
            append(initial, Stage.ADD, 0, 0),
            append(start, Stage.START, 0, 0),
            append(start, Stage.ADD, 1, 3),
            append(add, Stage.WAIT_FOR_LEARNER, 2, 3),
            append(add, Stage.WAIT_FOR_LEARNER, 1, 2),
            append(wait, Stage.REMOVE, 0, 0),
            append(four, Stage.RECHECK_FOUR, 0, 0),
            append(remove, Stage.CHECK_THREE, 1, 4),
            append(remove, Stage.CHECK_THREE, 2, 5),
            append(handedOff, Stage.CHECK_THREE, 1, 6),
            append(handedOff, Stage.CHECK_THREE, 2, 5))) {
      Files.write(file, invalid);
      assertThrows(IOException.class, () -> MoveJournal.read(work, saved, "ledger"));
    }
  }

  @Test
  void stopBeforeStartingTheLearnerIfTheJournalIsGone(@TempDir Path home) throws Exception {
    var saved = approve(home.resolve("plan"), 7, "ledger", "stock");
    var work = home.resolve("work");
    var run = MoveJournal.start(work, saved, slots);
    Files.delete(work.resolve("0"));

    var report =
        run.apply(
            (held, time) -> {
              assertEquals("stock", held.approval().group());
              return stock.startLearner("4");
            },
            () -> READY,
            WAIT);

    var failed = report.forGroup("ledger").attempt().orElseThrow();
    assertEquals(Outcome.FAILED, failed.outcome());
    assertEquals(Stage.START, failed.stage());
    assertFalse(Files.exists(work.resolve("0")));
    assertThrows(IOException.class, () -> MoveJournal.read(work, saved, "ledger"));
    assertTrue(MoveJournal.read(work, saved, "stock").removed().isPresent());
  }

  @Test
  void aChangedJournalStopsTheAddition(@TempDir Path home) throws Exception {
    var saved = approve(home.resolve("plan"), 7, "ledger");
    var work = home.resolve("work");
    var run = MoveJournal.start(work, saved, slots);
    var report =
        run.apply(
            (held, time) -> {
              var peer = ledger.startLearner("4");
              Files.write(work.resolve("0"), new byte[] {1}, StandardOpenOption.APPEND);
              return peer;
            },
            () -> READY,
            WAIT);

    var attempt = report.forGroup("ledger").attempt().orElseThrow();
    assertEquals(Outcome.FAILED, attempt.outcome());
    assertEquals(Stage.ADD, attempt.stage());
    assertTrue(attempt.added().isEmpty());
    assertTrue(ledger.peer("4").status().voters().isEmpty());
    assertFalse(ledger.awaitLeader().status().changingVoters());
    assertThrows(IOException.class, () -> MoveJournal.read(work, saved, "ledger"));
  }

  @Test
  void keepTheReceiptIfItsWriteFails() throws Exception {
    var plan = fleet.inspect("c", WAIT).drain("sunday");
    var ledgerChange = plan.approve("ledger", "4", 1);
    var run =
        new FleetRun(
            slots,
            plan,
            List.of(ledgerChange),
            (group, stage, receipt) -> {
              if (stage == Stage.WAIT_FOR_LEARNER) {
                assertEquals("ledger", receipt.orElseThrow().group());
                throw new IOException("disk full");
              }
            });

    var result = run.apply((slot, time) -> ledger.startLearner("4"), () -> READY, WAIT);
    var attempt = result.forGroup("ledger").attempt().orElseThrow();
    assertEquals(Outcome.FAILED, attempt.outcome());
    assertTrue(attempt.reason().contains("disk full"));
    assertTrue(attempt.removed().isEmpty());

    var current = ledger.awaitLeader().requireLeadership().readMembership(WAIT);
    assertEquals(attempt.added().orElseThrow().index(), current.configurationIndex());
    assertEquals(ledgerChange.during(), current.voters());
  }

  @Test
  void anotherVoterGoesDownDuringTheWrite() throws Exception {
    var plan = fleet.inspect("c", WAIT).drain("sunday");
    var ledgerChange = plan.approve("ledger", "4", 1);
    var down = new Conditions(Set.of("a", "c", "d"), List.of());
    var reports = new AtomicReference<>(READY);
    var run =
        new FleetRun(
            slots,
            plan,
            List.of(ledgerChange),
            (group, stage, receipt) -> {
              if (stage == Stage.TRANSFER) {
                reports.set(down);
              }
            });

    var result = run.apply((slot, time) -> ledger.startLearner("4"), reports::get, WAIT);
    var attempt = result.forGroup("ledger").attempt().orElseThrow();
    assertEquals(Outcome.BLOCKED, attempt.outcome());
    assertEquals(Stage.TRANSFER, attempt.stage());
    assertEquals(down, attempt.conditions().getLast());
    assertTrue(attempt.added().isPresent());
    assertTrue(attempt.removed().isEmpty());

    network.advanceTime(WAIT);
    assertEquals("3", ledger.awaitLeader().localPeer());
  }

  // The first write comes before the request. The second comes after C sees D win.
  private void slowWrite(Stage slow, String expectedLeader) throws InterruptedException {
    var plan = fleet.inspect("c", WAIT).drain("sunday");
    var ledgerChange = plan.approve("ledger", "4", 1);
    var run =
        new FleetRun(
            slots,
            plan,
            List.of(ledgerChange),
            (group, stage, receipt) -> {
              if (stage == slow) {
                network.advanceTime(WAIT);
              }
            });

    var result = run.apply((slot, time) -> ledger.startLearner("4"), () -> READY, WAIT);
    var attempt = result.forGroup("ledger").attempt().orElseThrow();
    assertEquals(Outcome.TIMED_OUT, attempt.outcome());
    assertEquals(slow, attempt.stage());
    assertTrue(attempt.added().isPresent());
    assertTrue(attempt.removed().isEmpty());

    network.advanceTime(WAIT);
    assertEquals(expectedLeader, ledger.awaitLeader().localPeer());
  }

  @Test
  void aSlowWriteCanUseUpTheHandoffTime() throws InterruptedException {
    slowWrite(Stage.TRANSFER, "3");
  }

  @Test
  void aSlowWriteCanUseUpTheTimeToRecheckTheVoters() throws InterruptedException {
    slowWrite(Stage.RECHECK_FOUR, "4");
  }

  @Test
  void interruptedDiskWorkStopsTheNextGroup() throws Exception {
    var plan = fleet.inspect("c", WAIT).drain("sunday");
    var selected = List.of(plan.approve("ledger", "4", 1), plan.approve("stock", "4", 1));
    var starts = new AtomicInteger();
    var run =
        new FleetRun(
            slots,
            plan,
            selected,
            (group, stage, receipt) -> {
              if (stage == Stage.CHECK_THREE) {
                Thread.currentThread().interrupt();
                throw new IOException("interrupted write");
              }
            });

    try {
      assertThrows(
          InterruptedException.class,
          () ->
              run.apply(
                  (slot, time) -> {
                    starts.incrementAndGet();
                    return ledger.startLearner("4");
                  },
                  () -> READY,
                  WAIT));
    } finally {
      assertTrue(Thread.interrupted());
    }

    var attempt = run.report().forGroup("ledger").attempt().orElseThrow();
    assertEquals(Outcome.INTERRUPTED, attempt.outcome());
    assertTrue(attempt.added().isPresent());
    assertTrue(attempt.removed().isPresent());
    assertEquals(1, starts.get());
    assertTrue(run.report().forGroup("stock").attempt().isEmpty());
  }
}
