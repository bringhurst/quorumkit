package org.quorumkit.registry;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;
import static org.quorumkit.registry.ProbeLinks.Desk.A;
import static org.quorumkit.registry.ProbeLinks.Desk.B;
import static org.quorumkit.registry.ProbeLinks.Desk.C;
import static org.quorumkit.registry.ProbeLinks.Desk.D;
import static org.quorumkit.registry.ProbeLinks.Desk.E;

import java.io.IOException;
import java.util.ArrayList;
import java.util.HashSet;
import java.util.List;
import java.util.Set;
import java.util.function.Consumer;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.AfterEach;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.condition.EnabledIfSystemProperty;
import org.junit.jupiter.params.ParameterizedTest;
import org.junit.jupiter.params.provider.CsvSource;
import org.junit.jupiter.params.provider.EnumSource;
import org.quorumkit.abd.Abd;
import org.quorumkit.abd.ReadResult;
import org.quorumkit.abd.Register;
import org.quorumkit.abd.Store;
import org.quorumkit.abd.WriteReceipt;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.paxos.Journal;
import org.quorumkit.paxos.Paxos;
import org.quorumkit.paxos.Replica;
import org.quorumkit.paxos.Status.Phase;
import org.quorumkit.paxos.Step;
import org.quorumkit.raft.ProbeClock;
import org.quorumkit.raft.SimulatedNetwork;
import org.quorumkit.registry.ProbeLinks.Desk;
import org.quorumkit.registry.ProbeLinks.Feed;
import org.quorumkit.registry.ProbeLinks.Link;
import org.quorumkit.swim.Report.Health;
import org.quorumkit.swim.Step.Outcome;

/// A and B can reach each other. Can they charge a fee? Can Bob read the board? Run both drivers on
/// the same links. The host tries responsive peers first and sends to the rest on a timer.
@NullMarked
final class HintTest {
  private static final StateMachine<Long, Long, Long> TOTAL =
      StateMachine.returningNewState(0L, Codec.int64(), Long::sum);

  private static final List<Desk> PAIR = List.of(A, C);
  private static final List<Desk> FOUR = List.of(A, B, C, D);
  private static final List<Desk> FIVE = List.of(A, B, C, D, E);

  private final ProbeClock clock = new ProbeClock(new SimulatedNetwork());
  private final ProbeLinks links = new ProbeLinks(clock);
  private List<Desk> seats = List.of();
  private final List<Replica<Long, Long, Long>> tills = new ArrayList<>();
  private final List<Register<String>> doors = new ArrayList<>();
  private final List<ReadResult<String>> answers = new ArrayList<>();
  private final List<WriteReceipt> writes = new ArrayList<>();
  private final List<Step.Applied<Long, Long>> charges = new ArrayList<>();

  private void open(Paxos fees, List<Desk> desks) throws IOException {
    seats = desks;
    var sign = Abd.singleWriter("sign", fees.size(), 0);
    for (int i = 0; i < fees.size(); i++) {
      tills.add(fees.create(i, Journal.memory(), TOTAL));
      doors.add(sign.create(i, Store.inMemory(), "Gale", Codec.utf8()));
    }

    fees(0, tills.getFirst().prepare());
    clock.advance(100);
    assertEquals(Phase.LEADER, tills.getFirst().status().phase());
  }

  @AfterEach
  void close() {
    doors.forEach(Register::close);
    tills.forEach(Replica::close);
  }

  private void fees(int from, Step<Long, Long> step) {
    assertFalse(step.more());
    if (from == 0) {
      charges.addAll(step.applied());
    }

    for (var packet : step.outgoing()) {
      int to = packet.to();
      links.send(
          seats.get(from),
          seats.get(to),
          () -> fees(to, tills.get(to).receive(from, packet.bytes())));
    }
  }

  private void sign(int from, org.quorumkit.abd.Step<String> step) {
    step.read().ifPresent(answers::add);
    step.written().ifPresent(writes::add);

    for (var packet : step.outgoing()) {
      int to = packet.to();
      links.send(
          seats.get(from),
          seats.get(to),
          () -> sign(to, doors.get(to).receive(from, packet.bytes())));
    }
  }

  @ParameterizedTest(name = "two pairs with probes {0}")
  @EnumSource(Feed.class)
  void neitherPairHasThreeVotes(Feed feed) throws IOException {
    pairs(side -> links.report(FOUR, side, feed));
  }

  private void split(Set<Desk> side, Consumer<Set<Desk>> sample) {
    links.partition(side);
    sample.accept(side);
  }

  private void pairs(Consumer<Set<Desk>> sample) throws IOException {
    open(Paxos.majority("fees", 4), FOUR);
    var a = tills.getFirst();
    var c = tills.get(2);
    fees(0, a.submit(3L));
    clock.advance(20);
    tills.forEach(till -> assertEquals(3L, till.readLocal()));

    split(Set.of(A, B), sample);
    fees(0, a.submit(7L));
    fees(2, c.prepare());
    sign(0, doors.getFirst().beginRead());
    sign(2, doors.get(2).beginRead());
    clock.advance(100);

    assertEquals(Phase.PREPARING, c.status().phase());
    assertThrows(IllegalStateException.class, () -> c.submit(11L));
    assertEquals(List.of(new Step.Applied<>(1, 3L, 3L)), charges);
    tills.forEach(till -> assertEquals(3L, till.readLocal()));
    assertTrue(answers.isEmpty());
    for (int peer : List.of(0, 2)) {
      assertEquals(org.quorumkit.abd.Status.Phase.QUERY, doors.get(peer).status().phase());
    }

    split(Set.of(), sample);
    fees(2, c.retry());
    sign(0, doors.getFirst().retry());
    sign(2, doors.get(2).retry());
    clock.advance(200);

    assertEquals(Phase.LEADER, c.status().phase());
    assertEquals(2, answers.size());
    assertEquals(List.of(0, 2), answers.stream().map(r -> r.request().owner()).sorted().toList());
    answers.forEach(answer -> assertEquals("Gale", answer.value()));
    tills.forEach(till -> assertEquals(10L, till.readLocal()));
    assertEquals(List.of(new Step.Applied<>(1, 3L, 3L), new Step.Applied<>(2, 7L, 10L)), charges);
  }

  // Flexible Paxos §3: a prepare needs four promises. A prepared ballot needs two votes.
  @ParameterizedTest(name = "flexible quorums with probes {0}")
  @EnumSource(Feed.class)
  void twoCanChargeAndThreeCanRead(Feed feed) throws IOException {
    flexible(side -> links.report(FIVE, side, feed));
  }

  private void flexible(Consumer<Set<Desk>> sample) throws IOException {
    open(new Paxos("fees", 5, 4, 2), FIVE);
    var a = tills.getFirst();
    var b = tills.get(1);
    var door = doors.get(1);

    split(Set.of(A, B), sample);
    fees(0, a.submit(5L));
    var read = door.beginRead();
    sign(1, read);
    clock.advance(40);

    assertEquals(List.of(new Step.Applied<>(1, 5L, 5L)), charges);
    assertEquals(5L, a.readLocal());
    assertEquals(5L, b.readLocal());
    assertEquals(0L, tills.get(2).readLocal());
    assertEquals(read.started(), door.status().pending());
    assertTrue(answers.isEmpty());

    fees(1, b.prepare());
    clock.advance(100);
    assertEquals(Phase.PREPARING, b.status().phase());

    split(Set.of(A, B, C), sample);
    fees(1, b.retry());
    sign(1, door.retry());
    clock.advance(100);
    assertEquals(Phase.PREPARING, b.status().phase());
    assertEquals(1, answers.size());
    assertEquals(read.started().orElseThrow(), answers.getFirst().request());
    assertEquals("Gale", answers.getFirst().value());

    split(Set.of(A, B, C, D), sample);
    fees(1, b.retry());
    clock.advance(100);
    assertEquals(Phase.LEADER, b.status().phase());
    assertEquals(5L, b.readLocal());

    split(Set.of(), sample);
    fees(1, b.submit(2L));
    clock.advance(100);
    fees(1, b.retry());
    clock.advance(100);
    tills.forEach(till -> assertEquals(7L, till.readLocal()));
    assertEquals(1, answers.size());
  }

  // Use just A and C, numbered 0 and 1. Each hop takes one millisecond. Each end that
  // suspects the other waits another five before sending. ABD reads make two round trips.
  @ParameterizedTest(name = "separate routes with probes {0}")
  @CsvSource({"OFF, 2, 2", "ACCURATE, 12, 2", "STALE, 2, 2", "CONTRADICTORY, 7, 7", "WRONG, 2, 12"})
  void probesAndVotesTakeDifferentRoutes(Feed feed, int first, int second) throws IOException {
    routes(side -> links.report(PAIR, side, feed), first, second);
  }

  private void routes(Consumer<Set<Desk>> sample, int first, int second) throws IOException {
    open(Paxos.majority("fees", 2), PAIR);
    var a = tills.getFirst();
    var writer = doors.getFirst();
    var reader = doors.getLast();

    // Drop the probes. Let every data packet through.
    sample.accept(Set.of(A));
    fees(0, a.submit(5L));
    var rename = writer.beginWrite("Steve");
    sign(0, rename);
    clock.advance(first - 1);
    assertTrue(charges.isEmpty());
    assertTrue(writes.isEmpty());

    clock.advance(1);
    assertEquals(List.of(new Step.Applied<>(1, 5L, 5L)), charges);
    assertEquals(rename.started().orElseThrow(), writes.getFirst().request());
    clock.advance(10);

    // Now only the probes work.
    links.partition(Set.of(A));
    sample.accept(Set.of());
    fees(0, a.submit(2L));
    var read = reader.beginRead();
    sign(1, read);
    clock.advance(30);
    assertEquals(1, charges.size());
    assertTrue(answers.isEmpty());
    assertEquals(read.started(), reader.status().pending());

    links.partition(Set.of());
    fees(0, a.retry());
    sign(1, reader.retry());
    clock.advance(second);
    assertEquals(new Step.Applied<>(2, 2L, 7L), charges.getLast());
    assertEquals(org.quorumkit.abd.Status.Phase.COPY, reader.status().phase());
    clock.advance(second - 1);
    assertTrue(answers.isEmpty());

    clock.advance(1);
    var answer = new ReadResult<>(read.started().orElseThrow(), writes.getFirst().tag(), "Steve");
    assertEquals(List.of(answer), answers);

    // Stop the feed. Every link returns to its usual delay.
    clock.advance(100);
    fees(0, a.submit(1L));
    clock.advance(2);
    assertEquals(new Step.Applied<>(3, 1L, 8L), charges.getLast());
    clock.advance(20);
    assertEquals(3, charges.size());
    assertEquals(1, writes.size());
    assertEquals(List.of(answer), answers);
    tills.forEach(till -> assertEquals(8L, till.readLocal()));
  }

  // Let each desk check every other desk once. The detector stops sampling after the first
  // split. The clients keep trying every voter through the repair.
  private void checkSplit(ProbeNetwork probes, Set<Desk> side) {
    if (!side.equals(Set.of(A, B))) {
      return;
    }

    var cuts = new HashSet<Link>();
    for (var from : seats) {
      for (var to : seats) {
        var link = new Link(from, to);
        if (ProbeLinks.cut(link, side)) {
          cuts.add(link);
        }
      }
    }

    probes.cut(cuts);
    for (int offset = 1; offset < seats.size(); offset++) {
      for (int i = 0; i < seats.size(); i++) {
        probes.probe(seats.get(i), seats.get((i + offset) % seats.size()));
      }

      clock.advance(10);
    }

    clock.advance(50);
    assertEquals(0, probes.full());
    assertEquals(0, probes.throttled());
    assertEquals(seats.size() * (seats.size() - 1), probes.rows().size());
    probes
        .rows()
        .forEach((link, row) ->
            assertEquals(cuts.contains(link) ? Health.DEAD : Health.ALIVE, row.report().state()));
  }

  @Test
  @EnabledIfSystemProperty(named = "quorumkit.swim", matches = "true")
  void eachPairDeclaresTheOtherDead() throws IOException {
    try (var probes = new ProbeNetwork(clock, FOUR, links::observe)) {
      pairs(side -> checkSplit(probes, side));
    }
  }

  @Test
  @EnabledIfSystemProperty(named = "quorumkit.swim", matches = "true")
  void aPreparedPairStillHasTwoVotes() throws IOException {
    try (var probes = new ProbeNetwork(clock, FIVE, links::observe)) {
      flexible(side -> checkSplit(probes, side));
    }
  }

  @Test
  @EnabledIfSystemProperty(named = "quorumkit.swim", matches = "true")
  void bothDesksRefuteDuringTheDataOutage() throws IOException {
    try (var probes = new ProbeNetwork(clock, PAIR, links::observe)) {
      routes(
          side -> {
            boolean lost = !side.isEmpty();
            probes.cut(lost ? Set.of(new Link(A, C), new Link(C, A)) : Set.of());
            probes.probe(A, C);
            probes.probe(C, A);
            clock.advance(10);

            probes
                .rows()
                .values()
                .forEach(row -> {
                  assertEquals(lost ? Health.SUSPECT : Health.ALIVE, row.report().state());
                  assertEquals(lost ? 0 : 1, row.report().incarnation());
                });
          },
          12,
          2);

      assertEquals(
          List.of(Outcome.MISSED, Outcome.MISSED, Outcome.DIRECT, Outcome.DIRECT),
          probes.results().stream().map(result -> result.outcome()).toList());
    }
  }

  @Test
  @EnabledIfSystemProperty(named = "quorumkit.swim", matches = "true")
  void cRefutesWhileTheFeeIsWaiting() throws IOException {
    open(Paxos.majority("fees", 2), PAIR);
    var ac = new Link(A, C);

    try (var probes = new ProbeNetwork(clock, PAIR, links::observe)) {
      // Cut the link with the first ping in flight. Repair it before the next probe.
      probes.probe(A, C);
      probes.cut(Set.of(ac));
      clock.advance(10);
      assertEquals(Health.SUSPECT, probes.view(ac).report().state());

      fees(0, tills.getFirst().submit(3L));
      probes.cut(Set.of());
      probes.probe(A, C);
      clock.advance(2);
      assertEquals(Health.ALIVE, probes.view(ac).report().state());
      assertEquals(1, probes.view(ac).report().incarnation());

      // The new name takes the fast route. The fee keeps its original send time.
      var change = doors.getFirst().beginWrite("Steve");
      sign(0, change);
      clock.advance(2);
      assertEquals(change.started().orElseThrow(), writes.getFirst().request());
      clock.advance(2);
      assertTrue(charges.isEmpty());

      clock.advance(1);
      assertEquals(List.of(new Step.Applied<>(1, 3L, 3L)), charges);
      clock.advance(100);
      assertEquals(1, charges.size());
      assertEquals(1, writes.size());
      assertEquals(Health.ALIVE, probes.view(ac).report().state());
    }
  }

  @Test
  @EnabledIfSystemProperty(named = "quorumkit.swim", matches = "true")
  void aWakesWithTwoAlarmsAndALateReply() throws IOException {
    open(Paxos.majority("fees", 2), PAIR);
    var ab = new Link(A, B);
    var ac = new Link(A, C);
    var ad = new Link(A, D);

    try (var probes = new ProbeNetwork(clock, FOUR, links::observe)) {
      probes.cut(Set.of(ab, ac));
      probes.probe(A, B);
      clock.advance(10);
      probes.probe(A, C);
      clock.advance(10);

      // D sends the ACK at 121 ms. A sleeps through both alarms and the whole helper window.
      probes.probe(A, D, B);
      clock.advance(1);
      probes.pause(A, 60);
      assertThrows(IllegalStateException.class, () -> probes.probe(A, D));
      clock.advance(59);
      assertEquals(2, probes.results().size());
      assertEquals(Health.SUSPECT, probes.view(ac).report().state());

      clock.advance(1);
      var late = probes.results().getLast();
      assertEquals(130, late.deadline());
      assertEquals(181, late.observedAt());
      assertEquals(Outcome.MISSED, late.outcome());
      assertEquals(Health.SUSPECT, probes.view(ad).report().state());
      for (var link : List.of(ab, ac)) {
        var row = probes.view(link);
        assertEquals(181, row.observedAt());
        assertEquals(Health.DEAD, row.report().state());
      }

      // A's packets to C take six milliseconds. C can answer in one.
      fees(0, tills.getFirst().submit(3L));
      var change = doors.getFirst().beginWrite("Steve");
      sign(0, change);
      clock.advance(6);
      assertTrue(charges.isEmpty());
      assertTrue(writes.isEmpty());

      clock.advance(1);
      assertEquals(new Step.Applied<>(1, 3L, 3L), charges.getFirst());
      assertEquals(change.started().orElseThrow(), writes.getFirst().request());

      // A first suspected C at 120 ms. Marking C dead cannot extend the delay past 220 ms.
      clock.advance(32);
      fees(0, tills.getFirst().submit(2L));
      sign(1, doors.getLast().beginRead());
      clock.advance(2);
      assertEquals(new Step.Applied<>(2, 2L, 5L), charges.getLast());
      assertTrue(answers.isEmpty());

      clock.advance(2);
      assertEquals("Steve", answers.getFirst().value());
      assertEquals(writes.getFirst().tag(), answers.getFirst().tag());

      clock.advance(100);
      assertEquals(3, probes.results().size());
      assertEquals(2, charges.size());
      assertEquals(1, writes.size());
      assertEquals(1, answers.size());
      tills.forEach(till -> assertEquals(5L, till.readLocal()));
    }
  }

  @Test
  void aSteadyStreamOfWrongReportsGetsOneDelayWindow() throws IOException {
    open(Paxos.majority("fees", 2), PAIR);
    var leader = tills.getFirst();
    var writer = doors.getFirst();

    // The first miss was at 100 ms. Keep reporting misses until the clock reaches 200 ms.
    for (int i = 0; i < 100; i++) {
      links.report(PAIR, Set.of(), Feed.WRONG);
    }

    fees(0, leader.submit(1L));
    sign(0, writer.beginWrite("Steve"));
    clock.advance(2);
    assertEquals(1, charges.size());
    assertEquals(1, writes.size());

    // A good report resets the policy. So does a quiet period of 100 ms.
    links.report(PAIR, Set.of(), Feed.ACCURATE);
    delayedCharge(leader);
    clock.advance(87);
    delayedCharge(leader);
  }

  private void delayedCharge(Replica<Long, Long, Long> leader) throws IOException {
    int before = charges.size();
    links.report(PAIR, Set.of(), Feed.WRONG);
    fees(0, leader.submit(1L));
    clock.advance(11);
    assertEquals(before, charges.size());

    clock.advance(1);
    assertEquals(before + 1, charges.size());
  }

  // A new report cannot postpone a packet already waiting on the five millisecond timer.
  @ParameterizedTest(name = "repeated reports with probes {0}")
  @CsvSource({"OFF, 2", "ACCURATE, 2", "STALE, 2", "CONTRADICTORY, 7", "WRONG, 12"})
  void repeatedReportsCannotStarveEitherDriver(Feed feed, int trip) throws IOException {
    open(Paxos.majority("fees", 2), PAIR);
    var a = tills.getFirst();
    var writer = doors.getFirst();

    links.report(PAIR, Set.of(), feed);
    fees(0, a.submit(2L));
    sign(0, writer.beginWrite("Steve"));
    for (int i = 0; i < trip; i++) {
      assertTrue(charges.isEmpty());
      assertTrue(writes.isEmpty());
      links.report(PAIR, Set.of(), feed);
    }
    assertEquals(List.of(new Step.Applied<>(1, 2L, 2L)), charges);
    assertEquals(1, writes.size());

    // Age starts when the probe ran. The report spent one millisecond on the way here.
    clock.advance(99);
    fees(0, a.submit(3L));
    sign(0, writer.beginWrite("Shirley"));
    clock.advance(2);
    assertEquals(new Step.Applied<>(2, 3L, 5L), charges.getLast());
    assertEquals(2, writes.size());

    var reader = doors.getLast();
    sign(1, reader.beginRead());
    clock.advance(4);
    assertEquals(1, answers.size());
    assertEquals("Shirley", answers.getFirst().value());
    assertEquals(writes.getLast().tag(), answers.getFirst().tag());
    tills.forEach(till -> assertEquals(5L, till.readLocal()));
  }
}
