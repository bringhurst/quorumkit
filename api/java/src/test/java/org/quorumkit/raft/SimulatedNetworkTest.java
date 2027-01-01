package org.quorumkit.raft;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertNotEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;
import static org.quorumkit.raft.ReplicaTest.SUMS;
import static org.quorumkit.raft.ReplicaTest.WAIT;

import java.time.Duration;
import java.util.ArrayList;
import java.util.List;
import java.util.SplittableRandom;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.Executors;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.Timeout;
import org.junit.jupiter.params.ParameterizedTest;
import org.junit.jupiter.params.provider.ValueSource;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;

/// All three groups call a voter A. Which votes can finish Alice's payment when two receipt
/// printers lose power? Run all three elections while the printers wait.
@NullMarked
@Timeout(20)
class SimulatedNetworkTest {
  private static Simulation.Plan group(String name) {
    return Simulation.group(name).voters("a", "b", "c").seed(42);
  }

  @Test
  void keepTheClockOnOnePlatformThread() throws Exception {
    var network = new SimulatedNetwork();
    var tick = Duration.ofMillis(10);
    var times = new ArrayList<Long>();
    network.clock.schedule(10, () -> times.add(network.nowMillis()));

    // A virtual thread can change carrier between two calls to the same native clock.
    try (var callers = Executors.newVirtualThreadPerTaskExecutor()) {
      callers
          .submit(() -> {
            assertThrows(IllegalStateException.class, SimulatedNetwork::new);
            assertThrows(IllegalStateException.class, () -> network.advanceTime(tick));
          })
          .get();
    }

    assertEquals(0, network.nowMillis());
    network.advanceTime(tick);
    assertEquals(List.of(10L), times);
    network.clock.shutdown();
  }

  @Test
  void aStalledGroupStillRunsItsNeighborsTimers() throws InterruptedException {
    var network = new SimulatedNetwork();
    var names = StateMachine.returningNewState("Dave", Codec.utf8(), (old, name) -> name);
    try (var fees = group("fees").openOn(network, SUMS);
        var permits = group("permits").openOn(network, names);
        var receipts = group("receipts").openOn(network, SUMS)) {
      receipts.crash(receipts.peer("a"));
      receipts.crash(receipts.peer("b"));
      assertThrows(RequestTimeoutException.class, () -> receipts.awaitLeader(WAIT));
      assertEquals(WAIT.toMillis(), fees.nowMillis());
      assertEquals(network.nowMillis(), permits.nowMillis());

      var payment = fees.awaitLeader(Duration.ofMillis(1)).submitWithPosition(3L);
      var name = permits.awaitLeader(Duration.ofMillis(1)).submitWithPosition("Steve");
      assertEquals(payment.position().index(), name.position().index());
      assertThrows(
          IllegalArgumentException.class,
          () -> receipts.peer("c").readAtLeast(payment.position(), WAIT));

      receipts.restart("a");
      assertEquals(0L, receipts.awaitLeader().readWithQuorum());
      assertEquals(3L, fees.peer("c").readAtLeast(payment.position(), WAIT));
      assertEquals("Steve", permits.peer("c").readAtLeast(name.position(), WAIT));
    }
  }

  @Test
  void loseOneDirectionInJustOneGroup() throws InterruptedException {
    var network = new SimulatedNetwork();
    try (var fees = group("fees").openOn(network, SUMS);
        var receipts = group("receipts").openOn(network, SUMS)) {
      network.advanceTime(WAIT);
      var leader = fees.awaitLeader();
      var other = receipts.awaitLeader();
      assertEquals(leader.localPeer(), other.localPeer());

      for (var id : leader.status().voters()) {
        if (!id.equals(leader.localPeer())) {
          fees.cut(id, leader.localPeer());
        }
      }

      int start = fees.trace().size();
      assertThrows(OutcomeUnknownException.class, () -> leader.submit(9L, Duration.ofMillis(150)));
      var packets = fees.trace().stream().skip(start).toList();
      assertTrue(
          packets.stream().anyMatch(line -> line.contains("deliver " + leader.localPeer() + " ")));
      assertTrue(
          packets.stream()
              .anyMatch(line -> line.contains("drop ") && line.endsWith(" " + leader.localPeer())));
      assertEquals(0L, leader.readLocal());
      assertEquals(2L, other.submit(2L));

      fees.healNetwork();
      network.advanceTime(Duration.ofMillis(200));
      assertEquals(9L, leader.readWithQuorum());
      assertEquals(2L, other.readWithQuorum());
    }
  }

  @Test
  void oneGroupCanCloseWhileAnotherRestarts() throws InterruptedException {
    var network = new SimulatedNetwork();
    try (var fees = group("fees").openOn(network, SUMS)) {
      var first = fees.awaitLeader();
      var payment = first.submitWithPosition(7L);
      fees.crash(first);

      try (var receipts = group("receipts").openOn(network, SUMS)) {
        assertThrows(IllegalArgumentException.class, () -> group("fees").openOn(network, SUMS));
        assertEquals(1L, receipts.awaitLeader().submit(1L));
      }

      var next = fees.awaitLeader();
      assertNotEquals(first.localPeer(), next.localPeer());
      var back = fees.restart(first.localPeer());
      assertEquals(7L, back.readAtLeast(payment.position(), WAIT));
      assertEquals(10L, next.submit(3L));
    }
  }

  @Test
  void tiedRequestsSurviveBothProcesses() {
    var network = new SimulatedNetwork();
    var fees = network.join("fees", 42);
    var receipts = network.join("receipts", 42);
    record Delivery(long time, String from, int value) {}

    var received = new ArrayList<Delivery>();
    Transport.Receiver listener =
        (from, packet) -> {
          received.add(new Delivery(network.nowMillis(), from, packet[0]));
          return CompletableFuture.completedFuture(packet);
        };

    // Both channels use the same seed. Stop A and B before the two packets arrive.
    Transport.Receiver stopped =
        (from, packet) -> {
          throw new AssertionError("Packet reached a stopped voter");
        };
    var a = fees.bind("fees", "a", stopped);
    var b = fees.bind("fees", "b", stopped);
    var first = fees.send("fees", "a", "b", new byte[] {3});
    var second = receipts.send("receipts", "c", "b", new byte[] {7});
    a.close();
    b.close();
    assertEquals(1, fees.inFlight());
    assertEquals(1, receipts.inFlight());

    try (var restarted = fees.bind("fees", "b", listener);
        var printer = receipts.bind("receipts", "b", listener)) {
      network.advanceTime(Duration.ofMillis(30));
      assertEquals(3, first.toCompletableFuture().resultNow()[0]);
      assertEquals(7, second.toCompletableFuture().resultNow()[0]);
      assertEquals(0, fees.inFlight());
      assertEquals(0, receipts.inFlight());

      long time = received.getFirst().time();
      assertEquals(List.of(new Delivery(time, "a", 3), new Delivery(time, "c", 7)), received);
    }

    fees.leave();
    receipts.leave();
  }

  @Test
  void refusedOfferStaysWithTheSender() {
    var network = new SimulatedNetwork();
    var fees = network.join("fees", 42);
    var returned = new ArrayList<String>();
    assertThrows(
        IllegalArgumentException.class,
        () -> fees.offer("a", "", new byte[] {7}, () -> returned.add("wire")));

    // The clock refused the destination. The sender already took its
    // packet back. Closing the channel must find no copy to release.
    assertEquals(0, fees.inFlight());
    fees.leave();
    assertTrue(returned.isEmpty());
  }

  @Test
  void releaseAnOfferAfterDeliveryLossOrClose() {
    var network = new SimulatedNetwork();
    var fees = network.join("fees", 42);
    var returned = new ArrayList<String>();
    var late = fees.offer("a", "b", new byte[] {7}, () -> returned.add("wire"));
    assertTrue(returned.isEmpty());
    fees.cut("a", "b");
    network.advanceTime(Duration.ofMillis(30));
    assertFalse(late.toCompletableFuture().isDone());
    assertEquals(List.of("wire"), returned);

    var lost = fees.offer("a", "b", new byte[] {7}, () -> returned.add("cut"));
    assertFalse(lost.toCompletableFuture().isDone());
    assertEquals(List.of("wire", "cut"), returned);
    fees.heal();
    var stopped = fees.offer("a", "b", new byte[] {7}, () -> returned.add("close"));
    fees.leave();
    assertFalse(stopped.toCompletableFuture().isDone());
    assertEquals(List.of("wire", "cut", "close"), returned);
  }

  @Test
  void discardPacketsWhenTheWholeHistoryCloses() {
    var network = new SimulatedNetwork();
    var fees = network.join("fees", 42);
    var other = network.join("receipts", 7);
    var stale = fees.send("fees", "a", "b", new byte[] {3});
    fees.leave();

    var fresh = network.join("fees", 42);
    var seen = new ArrayList<Byte>();
    try (var b =
        fresh.bind(
            "fees",
            "b",
            (from, packet) -> {
              seen.add(packet[0]);
              return CompletableFuture.completedFuture(packet);
            })) {
      var payment = fresh.send("fees", "a", "b", new byte[] {5});
      network.advanceTime(Duration.ofMillis(30));
      assertTrue(payment.toCompletableFuture().isDone());
      assertFalse(stale.toCompletableFuture().isDone());
      assertEquals(List.of((byte) 5), seen);
    }

    fresh.leave();
    other.leave();
  }

  @ParameterizedTest
  @ValueSource(longs = {42, 0, 1, -42, Long.MIN_VALUE, Long.MAX_VALUE})
  void replayTheJavaPacketClock(long seed) {
    // Use the generator from the original Java host. Every round trip draws twice.
    var delays = new SplittableRandom(seed).split();
    var network = new SimulatedNetwork();
    var fees = network.join("fees", seed);
    var arrivals = new ArrayList<Long>();
    try (var office =
        fees.bind(
            "fees",
            "south",
            (peer, packet) -> {
              arrivals.add(network.nowMillis());
              return CompletableFuture.completedFuture(packet);
            })) {
      for (int i = 0; i < 128; i++) {
        long arrival = network.nowMillis() + delays.nextInt(1, 15);
        long reply = arrival + delays.nextInt(1, 15);
        var result = fees.send("fees", "north", "south", new byte[] {3}).toCompletableFuture();

        network.advanceTime(Duration.ofMillis(reply - network.nowMillis() - 1));
        assertEquals(arrival, arrivals.get(i));
        assertFalse(result.isDone());
        network.advanceTime(Duration.ofMillis(1));
        assertEquals(3, result.resultNow()[0]);
      }
    } finally {
      fees.leave();
    }
  }

  @Test
  void cancellingAnOldTimerCannotRemoveTheFirstTimerOnANewClock() {
    var network = new SimulatedNetwork();
    var old = network.join("fees", 42);
    var seen = new ArrayList<Long>();
    var cancel = network.clock.schedule(12, () -> seen.add(0L));
    network.advanceTime(Duration.ofMillis(10));
    old.leave();

    // Closing the last group cleared the queue. The new group reuses ticket one at 10 ms.
    var next = network.join("fees", 42);
    try {
      network.clock.schedule(12, () -> seen.add(network.nowMillis()));
      cancel.run();
      network.advanceTime(Duration.ofMillis(2));
      assertEquals(List.of(12L), seen);
    } finally {
      next.leave();
    }
  }

  @Test
  void anotherGroupCannotChangePacketDelays() throws InterruptedException {
    List<String> alone;
    try (var fees = group("fees").open(SUMS)) {
      fees.awaitLeader().submit(2L);
      alone = fees.trace();
    }

    var network = new SimulatedNetwork();
    try (var stock = group("permits").openOn(network, SUMS);
        var fees = group("fees").openOn(network, SUMS)) {
      stock.isolate("a");
      fees.awaitLeader().submit(2L);
      assertEquals(alone, fees.trace());
    }
  }
}
