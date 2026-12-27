package org.quorumkit.shop;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.io.IOException;
import java.util.ArrayList;
import java.util.List;
import java.util.Set;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.AfterEach;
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
import org.quorumkit.raft.ScriptedProbes;
import org.quorumkit.raft.ScriptedProbes.Feed;

/// A and B can reach each other. Can they sell an order? Can Bo read the sign? Run both drivers on
/// the same links. The host tries responsive peers first and sends to the rest on a timer.
@NullMarked
final class HintTest {
  private static final StateMachine<Long, Long, Long> TOTAL =
      StateMachine.returningNewState(0L, Codec.int64(), Long::sum);

  private final ScriptedProbes probes = new ScriptedProbes();
  private final List<Replica<Long, Long, Long>> tills = new ArrayList<>();
  private final List<Register<String>> doors = new ArrayList<>();
  private final List<ReadResult<String>> answers = new ArrayList<>();
  private final List<WriteReceipt> writes = new ArrayList<>();
  private final List<Step.Applied<Long, Long>> sales = new ArrayList<>();

  private void open(Paxos orders) throws IOException {
    var sign = Abd.singleWriter("sign", orders.size(), 0);
    for (int i = 0; i < orders.size(); i++) {
      tills.add(orders.create(i, Journal.memory(), TOTAL));
      doors.add(sign.create(i, Store.inMemory(), "Moon", Codec.utf8()));
    }

    orders(0, tills.getFirst().prepare());
    probes.advance(100);
    assertEquals(Phase.LEADER, tills.getFirst().status().phase());
  }

  @AfterEach
  void close() {
    doors.forEach(Register::close);
    tills.forEach(Replica::close);
  }

  private void orders(int from, Step<Long, Long> step) {
    assertFalse(step.more());
    if (from == 0) {
      sales.addAll(step.applied());
    }

    for (var packet : step.outgoing()) {
      int to = packet.to();
      probes.send(from, to, () -> orders(to, tills.get(to).receive(from, packet.bytes())));
    }
  }

  private void sign(int from, org.quorumkit.abd.Step<String> step) {
    step.read().ifPresent(answers::add);
    step.written().ifPresent(writes::add);

    for (var packet : step.outgoing()) {
      int to = packet.to();
      probes.send(from, to, () -> sign(to, doors.get(to).receive(from, packet.bytes())));
    }
  }

  @ParameterizedTest(name = "two pairs with probes {0}")
  @EnumSource(Feed.class)
  void neitherPairHasThreeVotes(Feed feed) throws IOException {
    open(Paxos.majority("orders", 4));
    var a = tills.getFirst();
    var c = tills.get(2);
    orders(0, a.submit(3L));
    probes.advance(20);
    tills.forEach(till -> assertEquals(3L, till.readLocal()));

    probes.split(4, Set.of(0, 1), feed);
    orders(0, a.submit(7L));
    orders(2, c.prepare());
    sign(0, doors.getFirst().beginRead());
    sign(2, doors.get(2).beginRead());
    probes.advance(100);

    assertEquals(Phase.PREPARING, c.status().phase());
    assertThrows(IllegalStateException.class, () -> c.submit(11L));
    assertEquals(List.of(new Step.Applied<>(1, 3L, 3L)), sales);
    tills.forEach(till -> assertEquals(3L, till.readLocal()));
    assertTrue(answers.isEmpty());
    for (int peer : List.of(0, 2)) {
      assertEquals(org.quorumkit.abd.Status.Phase.QUERY, doors.get(peer).status().phase());
    }

    probes.heal(4, feed);
    orders(2, c.retry());
    sign(0, doors.getFirst().retry());
    sign(2, doors.get(2).retry());
    probes.advance(200);

    assertEquals(Phase.LEADER, c.status().phase());
    assertEquals(2, answers.size());
    assertEquals(List.of(0, 2), answers.stream().map(r -> r.request().owner()).sorted().toList());
    answers.forEach(answer -> assertEquals("Moon", answer.value()));
    tills.forEach(till -> assertEquals(10L, till.readLocal()));
    assertEquals(List.of(new Step.Applied<>(1, 3L, 3L), new Step.Applied<>(2, 7L, 10L)), sales);
  }

  // Flexible Paxos §3: a prepare needs four promises. A prepared ballot needs two votes.
  @ParameterizedTest(name = "flexible quorums with probes {0}")
  @EnumSource(Feed.class)
  void twoCanSellAndThreeCanRead(Feed feed) throws IOException {
    open(new Paxos("orders", 5, 4, 2));
    var a = tills.getFirst();
    var b = tills.get(1);
    var door = doors.get(1);

    probes.split(5, Set.of(0, 1), feed);
    orders(0, a.submit(5L));
    var read = door.beginRead();
    sign(1, read);
    probes.advance(40);

    assertEquals(List.of(new Step.Applied<>(1, 5L, 5L)), sales);
    assertEquals(5L, a.readLocal());
    assertEquals(5L, b.readLocal());
    assertEquals(0L, tills.get(2).readLocal());
    assertEquals(read.started(), door.status().pending());
    assertTrue(answers.isEmpty());

    orders(1, b.prepare());
    probes.advance(100);
    assertEquals(Phase.PREPARING, b.status().phase());

    probes.split(5, Set.of(0, 1, 2), feed);
    orders(1, b.retry());
    sign(1, door.retry());
    probes.advance(100);
    assertEquals(Phase.PREPARING, b.status().phase());
    assertEquals(1, answers.size());
    assertEquals(read.started().orElseThrow(), answers.getFirst().request());
    assertEquals("Moon", answers.getFirst().value());

    probes.split(5, Set.of(0, 1, 2, 3), feed);
    orders(1, b.retry());
    probes.advance(100);
    assertEquals(Phase.LEADER, b.status().phase());
    assertEquals(5L, b.readLocal());

    probes.heal(5, feed);
    orders(1, b.submit(2L));
    probes.advance(100);
    orders(1, b.retry());
    probes.advance(100);
    tills.forEach(till -> assertEquals(7L, till.readLocal()));
    assertEquals(1, answers.size());
  }

  // Use just A and C, numbered 0 and 1. Each hop takes one millisecond. Each end that
  // suspects the other waits another five before sending. ABD reads make two round trips.
  @ParameterizedTest(name = "separate routes with probes {0}")
  @CsvSource({"OFF, 2, 2", "ACCURATE, 12, 2", "STALE, 2, 2", "CONTRADICTORY, 7, 7", "WRONG, 2, 12"})
  void probesAndVotesTakeDifferentRoutes(Feed feed, int first, int second) throws IOException {
    open(Paxos.majority("orders", 2));
    var a = tills.getFirst();
    var writer = doors.getFirst();
    var reader = doors.getLast();

    // Drop the probes. Let every data packet through.
    probes.report(2, Set.of(0), feed);
    orders(0, a.submit(5L));
    var rename = writer.beginWrite("Steve");
    sign(0, rename);
    probes.advance(first - 1);
    assertTrue(sales.isEmpty());
    assertTrue(writes.isEmpty());

    probes.advance(1);
    assertEquals(List.of(new Step.Applied<>(1, 5L, 5L)), sales);
    assertEquals(rename.started().orElseThrow(), writes.getFirst().request());
    probes.advance(10);

    // Now only the probes work.
    probes.partition(Set.of(0));
    probes.report(2, Set.of(), feed);
    orders(0, a.submit(2L));
    var read = reader.beginRead();
    sign(1, read);
    probes.advance(30);
    assertEquals(1, sales.size());
    assertTrue(answers.isEmpty());
    assertEquals(read.started(), reader.status().pending());

    probes.partition(Set.of());
    orders(0, a.retry());
    sign(1, reader.retry());
    probes.advance(second);
    assertEquals(new Step.Applied<>(2, 2L, 7L), sales.getLast());
    assertEquals(org.quorumkit.abd.Status.Phase.COPY, reader.status().phase());
    probes.advance(second - 1);
    assertTrue(answers.isEmpty());

    probes.advance(1);
    var answer = new ReadResult<>(read.started().orElseThrow(), writes.getFirst().tag(), "Steve");
    assertEquals(List.of(answer), answers);

    // Stop the feed. Every link returns to its usual delay.
    probes.advance(100);
    orders(0, a.submit(1L));
    probes.advance(2);
    assertEquals(new Step.Applied<>(3, 1L, 8L), sales.getLast());
    probes.advance(20);
    assertEquals(3, sales.size());
    assertEquals(1, writes.size());
    assertEquals(List.of(answer), answers);
    tills.forEach(till -> assertEquals(8L, till.readLocal()));
  }

  // A new report cannot postpone a packet already waiting on the five millisecond timer.
  @ParameterizedTest(name = "repeated reports with probes {0}")
  @CsvSource({"OFF, 2", "ACCURATE, 2", "STALE, 2", "CONTRADICTORY, 7", "WRONG, 12"})
  void repeatedReportsCannotStarveEitherDriver(Feed feed, int trip) throws IOException {
    open(Paxos.majority("orders", 2));
    var a = tills.getFirst();
    var writer = doors.getFirst();

    probes.report(2, Set.of(), feed);
    orders(0, a.submit(2L));
    sign(0, writer.beginWrite("Steve"));
    for (int i = 0; i < trip; i++) {
      assertTrue(sales.isEmpty());
      assertTrue(writes.isEmpty());
      probes.report(2, Set.of(), feed);
    }
    assertEquals(List.of(new Step.Applied<>(1, 2L, 2L)), sales);
    assertEquals(1, writes.size());

    // Age starts when the probe ran. The report spent one millisecond on the way here.
    probes.advance(99);
    orders(0, a.submit(3L));
    sign(0, writer.beginWrite("Shirley"));
    probes.advance(2);
    assertEquals(new Step.Applied<>(2, 3L, 5L), sales.getLast());
    assertEquals(2, writes.size());

    var reader = doors.getLast();
    sign(1, reader.beginRead());
    probes.advance(4);
    assertEquals(1, answers.size());
    assertEquals("Shirley", answers.getFirst().value());
    assertEquals(writes.getLast().tag(), answers.getFirst().tag());
    tills.forEach(till -> assertEquals(5L, till.readLocal()));
  }
}
