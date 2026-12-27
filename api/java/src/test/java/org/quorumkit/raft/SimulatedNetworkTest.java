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
import java.util.concurrent.CompletableFuture;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.Timeout;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;

/// All three groups call a voter A. Which votes can finish Ada's order when two receipt printers
/// lose power? Run all three elections while the printers wait.
@NullMarked
@Timeout(20)
class SimulatedNetworkTest {
  private static Simulation.Plan group(String name) {
    return Simulation.group(name).voters("a", "b", "c").seed(42);
  }

  @Test
  void aStalledGroupStillRunsItsNeighborsTimers() throws InterruptedException {
    var network = new SimulatedNetwork();
    var names = StateMachine.returningNewState("Moon", Codec.utf8(), (old, name) -> name);
    try (var orders = group("orders").openOn(network, SUMS);
        var inventory = group("inventory").openOn(network, names);
        var receipts = group("receipts").openOn(network, SUMS)) {
      receipts.crash(receipts.peer("a"));
      receipts.crash(receipts.peer("b"));
      assertThrows(RequestTimeoutException.class, () -> receipts.awaitLeader(WAIT));
      assertEquals(WAIT.toMillis(), orders.nowMillis());
      assertEquals(network.nowMillis(), inventory.nowMillis());

      var sale = orders.awaitLeader(Duration.ofMillis(1)).submitWithPosition(3L);
      var name = inventory.awaitLeader(Duration.ofMillis(1)).submitWithPosition("Steve");
      assertEquals(sale.position().index(), name.position().index());
      assertThrows(
          IllegalArgumentException.class,
          () -> receipts.peer("c").readAtLeast(sale.position(), WAIT));

      receipts.restart("a");
      assertEquals(0L, receipts.awaitLeader().readWithQuorum());
      assertEquals(3L, orders.peer("c").readAtLeast(sale.position(), WAIT));
      assertEquals("Steve", inventory.peer("c").readAtLeast(name.position(), WAIT));
    }
  }

  @Test
  void loseOneDirectionInJustOneGroup() throws InterruptedException {
    var network = new SimulatedNetwork();
    try (var orders = group("orders").openOn(network, SUMS);
        var receipts = group("receipts").openOn(network, SUMS)) {
      network.advanceTime(WAIT);
      var leader = orders.awaitLeader();
      var other = receipts.awaitLeader();
      assertEquals(leader.localPeer(), other.localPeer());

      for (var id : leader.status().voters()) {
        if (!id.equals(leader.localPeer())) {
          orders.cut(id, leader.localPeer());
        }
      }

      int start = orders.trace().size();
      assertThrows(OutcomeUnknownException.class, () -> leader.submit(9L, Duration.ofMillis(150)));
      var packets = orders.trace().stream().skip(start).toList();
      assertTrue(
          packets.stream().anyMatch(line -> line.contains("deliver " + leader.localPeer() + " ")));
      assertTrue(
          packets.stream()
              .anyMatch(line -> line.contains("drop ") && line.endsWith(" " + leader.localPeer())));
      assertEquals(0L, leader.readLocal());
      assertEquals(2L, other.submit(2L));

      orders.healNetwork();
      network.advanceTime(Duration.ofMillis(200));
      assertEquals(9L, leader.readWithQuorum());
      assertEquals(2L, other.readWithQuorum());
    }
  }

  @Test
  void oneGroupCanCloseWhileAnotherRestarts() throws InterruptedException {
    var network = new SimulatedNetwork();
    try (var orders = group("orders").openOn(network, SUMS)) {
      var first = orders.awaitLeader();
      var sale = first.submitWithPosition(7L);
      orders.crash(first);

      try (var receipts = group("receipts").openOn(network, SUMS)) {
        assertThrows(IllegalArgumentException.class, () -> group("orders").openOn(network, SUMS));
        assertEquals(1L, receipts.awaitLeader().submit(1L));
      }

      var next = orders.awaitLeader();
      assertNotEquals(first.localPeer(), next.localPeer());
      var back = orders.restart(first.localPeer());
      assertEquals(7L, back.readAtLeast(sale.position(), WAIT));
      assertEquals(10L, next.submit(3L));
    }
  }

  @Test
  void tiedRequestsSurviveBothProcesses() {
    var network = new SimulatedNetwork();
    var orders = network.join("orders", 42);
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
    var a = orders.bind("orders", "a", stopped);
    var b = orders.bind("orders", "b", stopped);
    var first = orders.send("orders", "a", "b", new byte[] {3});
    var second = receipts.send("receipts", "c", "b", new byte[] {7});
    a.close();
    b.close();

    try (var restarted = orders.bind("orders", "b", listener);
        var printer = receipts.bind("receipts", "b", listener)) {
      network.advanceTime(Duration.ofMillis(30));
      assertEquals(3, first.toCompletableFuture().resultNow()[0]);
      assertEquals(7, second.toCompletableFuture().resultNow()[0]);

      long time = received.getFirst().time();
      assertEquals(List.of(new Delivery(time, "a", 3), new Delivery(time, "c", 7)), received);
    }

    orders.leave();
    receipts.leave();
  }

  @Test
  void discardPacketsWhenTheWholeHistoryCloses() {
    var network = new SimulatedNetwork();
    var orders = network.join("orders", 42);
    var other = network.join("receipts", 7);
    var stale = orders.send("orders", "a", "b", new byte[] {3});
    orders.leave();

    var fresh = network.join("orders", 42);
    var seen = new ArrayList<Byte>();
    try (var b =
        fresh.bind(
            "orders",
            "b",
            (from, packet) -> {
              seen.add(packet[0]);
              return CompletableFuture.completedFuture(packet);
            })) {
      var sale = fresh.send("orders", "a", "b", new byte[] {5});
      network.advanceTime(Duration.ofMillis(30));
      assertTrue(sale.toCompletableFuture().isDone());
      assertFalse(stale.toCompletableFuture().isDone());
      assertEquals(List.of((byte) 5), seen);
    }

    fresh.leave();
    other.leave();
  }

  @Test
  void anotherGroupCannotChangePacketDelays() throws InterruptedException {
    List<String> alone;
    try (var orders = group("orders").open(SUMS)) {
      orders.awaitLeader().submit(2L);
      alone = orders.trace();
    }

    var network = new SimulatedNetwork();
    try (var stock = group("inventory").openOn(network, SUMS);
        var orders = group("orders").openOn(network, SUMS)) {
      stock.isolate("a");
      orders.awaitLeader().submit(2L);
      assertEquals(alone, orders.trace());
    }
  }
}
