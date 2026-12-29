package org.quorumkit.registry;

import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertInstanceOf;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardOpenOption;
import java.time.Duration;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.CompletionException;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.Timeout;
import org.junit.jupiter.api.io.TempDir;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.raft.Raft;
import org.quorumkit.raft.Simulation;
import org.quorumkit.raft.Transport;
import org.quorumkit.registry.Placement.Host;
import org.quorumkit.registry.RaftFleet.Route;
import org.quorumkit.registry.SpareSlots.Conditions;
import org.quorumkit.registry.SpareSlots.Held;
import org.quorumkit.registry.SpareSlots.Spare;

/// D restarts twice. Which move owns its disk? Does it still have all nine orders?
@NullMarked
@Timeout(30)
class LearnerDiskTest {
  private static final StateMachine<Long, Long, Long> TOTAL =
      StateMachine.returningNewState(0L, Codec.int64(), Long::sum).snapshotsWith(Codec.int64());
  private static final Duration WAIT = Duration.ofSeconds(8);
  private static final Spare SPARE = new Spare("orders", "d", "4");
  private static final List<Host> HOSTS =
      List.of(
          new Host("a", "west", 0),
          new Host("b", "north", 0),
          new Host("c", "east", 0),
          new Host("d", "east", 1));
  private static final Map<String, String> PEERS = Map.of("a", "1", "b", "2", "c", "3");

  private static Held hold(RaftFleet fleet, String plan) throws InterruptedException {
    var approval = fleet.inspect("c", WAIT).drain(plan).approve("orders", "4", 1);
    var slots = new SpareSlots(fleet, List.of(SPARE));
    var ready = new Conditions(Set.of("a", "b", "c", "d"), List.of());

    return assertInstanceOf(Held.class, slots.reserve(approval, () -> ready, WAIT));
  }

  @Test
  void restartBeforeAndAfterPromotion(@TempDir Path home) throws Exception {
    var bus = new LocalRoutes();
    var group = Raft.group("orders");
    var first =
        group.localPeer("1").directory(home.resolve("a")).transport(bus.link("orders", "1"));
    var second =
        group.localPeer("2").directory(home.resolve("b")).transport(bus.link("orders", "2"));
    var third =
        group.localPeer("3").directory(home.resolve("c")).transport(bus.link("orders", "3"));
    var disk = new LearnerDisk<>(SPARE, home.resolve("d"), bus.link("orders", "4"), TOTAL);

    try (var a = first.bootstrap("1").open(TOTAL);
        var b = second.joinAsLearner().open(TOTAL);
        var c = third.joinAsLearner().open(TOTAL)) {
      var leader = a.awaitLeadership(WAIT);
      leader.addVoter("2", WAIT);
      leader.addVoter("3", WAIT);
      assertEquals(7L, leader.submit(7L));
      a.saveSnapshot();
      var sale = leader.submitWithPosition(2L);

      var route = new Route("orders", PEERS, time -> a);
      var fleet = new RaftFleet(HOSTS, List.of(route), () -> System.nanoTime() / 1_000_000);
      var held = hold(fleet, "sunday");
      var approval = held.approval();
      assertThrows(IOException.class, () -> disk.reopen(approval));

      try (var d = disk.create(held)) {
        assertEquals("4", d.localPeer());
        assertTrue(d.status().voters().isEmpty());
        assertThrows(IOException.class, () -> disk.create(held));
        var busy = assertThrows(CompletionException.class, () -> disk.reopen(approval));
        assertInstanceOf(IllegalStateException.class, busy.getCause());
        assertEquals(approval.original(), leader.readMembership(WAIT));
      }

      try (var d = disk.reopen(approval)) {
        assertTrue(d.status().voters().isEmpty());
        leader.addVoterIfCurrent(approval.learner(), approval.original(), WAIT);
        var four = leader.readMembership(WAIT);
        assertTrue(four.stable());
        assertEquals(approval.during(), four.voters());
        assertEquals(9L, d.readAtLeast(sale.position(), WAIT));
        assertTrue(d.status().snapshotIndex() > 0);
      }

      try (var d = disk.reopen(approval)) {
        var next = leader.submitWithPosition(4L);
        assertEquals(13L, d.readAtLeast(next.position(), WAIT));
        assertEquals(13L, b.readAtLeast(next.position(), WAIT));
        assertEquals(13L, c.readAtLeast(next.position(), WAIT));
        assertEquals(approval.during(), d.status().voters());
      }
    }
  }

  @Test
  void theStoreSurvivesAFailedBind(@TempDir Path home) throws Exception {
    var bus = new LocalRoutes();
    var slot = home.resolve("d");
    var disk = new LearnerDisk<>(SPARE, slot, bus.link("orders", "4"), TOTAL);

    try (var simulation = Simulation.group("orders").voters("1", "2", "3").open(TOTAL)) {
      var route = new Route("orders", PEERS, simulation::awaitLeader);
      var fleet = new RaftFleet(HOSTS, List.of(route), simulation::nowMillis);
      var held = hold(fleet, "sunday");
      var other = bus.link("orders", "4");

      try (var busy =
          other.bind("orders", "4", (from, bytes) -> CompletableFuture.completedFuture(bytes))) {
        var failure = assertThrows(CompletionException.class, () -> disk.create(held));
        assertInstanceOf(IllegalStateException.class, failure.getCause());
      }

      assertThrows(IOException.class, () -> disk.create(held));
      try (var reopened = disk.reopen(held.approval())) {
        assertTrue(reopened.status().voters().isEmpty());
      }
    }
  }

  @Test
  void aMissingOrDamagedStoreNeedsTheOperator(@TempDir Path home) throws Exception {
    var slot = home.resolve("d");
    var bus = new LocalRoutes();
    var disk = new LearnerDisk<>(SPARE, slot, bus.link("orders", "4"), TOTAL);

    try (var simulation = Simulation.group("orders").voters("1", "2", "3").open(TOTAL)) {
      var route = new Route("orders", PEERS, simulation::awaitLeader);
      var fleet = new RaftFleet(HOSTS, List.of(route), simulation::nowMillis);
      var held = hold(fleet, "sunday");
      var approval = held.approval();
      var wrong = new Spare("orders", "e", "4");
      var other = new LearnerDisk<>(wrong, slot, bus.link("orders", "4"), TOTAL);
      assertThrows(IllegalArgumentException.class, () -> other.create(held));

      try (var d = disk.create(held)) {
        assertTrue(d.status().voters().isEmpty());
      }

      var label = slot.resolve("owner");
      var original = Files.readAllBytes(label);
      var later = hold(fleet, "monday");
      assertThrows(IOException.class, () -> disk.reopen(later.approval()));
      var changed = approval.plan().approve("orders", "4", 0);
      assertThrows(IOException.class, () -> disk.reopen(changed));
      assertArrayEquals(original, Files.readAllBytes(label));

      Files.write(label, new byte[] {1}, StandardOpenOption.APPEND);
      assertThrows(IOException.class, () -> disk.reopen(approval));
      Files.write(label, new byte[] {1});
      assertThrows(IOException.class, () -> disk.reopen(approval));
      Files.delete(label);
      assertThrows(IOException.class, () -> disk.reopen(approval));
      assertThrows(IOException.class, () -> disk.create(held));

      Files.write(label, original);
      Files.move(slot.resolve("quorumkit"), home.resolve("unmounted"));
      var missing = assertThrows(CompletionException.class, () -> disk.reopen(approval));
      assertInstanceOf(IllegalStateException.class, missing.getCause());
      assertThrows(IOException.class, () -> disk.create(held));

      var otherGroup = Raft.group("returns").localPeer("4").directory(slot);
      try (var returns = otherGroup.bootstrap("4").open(TOTAL)) {
        assertEquals(5L, returns.awaitLeadership(WAIT).submit(5L));
      }

      var foreign = assertThrows(CompletionException.class, () -> disk.reopen(approval));
      assertInstanceOf(IllegalStateException.class, foreign.getCause());
      try (var returns = otherGroup.open(TOTAL)) {
        assertEquals(5L, returns.awaitLeadership(WAIT).readWithQuorum());
      }

      assertEquals(List.of("1", "2", "3"), simulation.awaitLeader().status().voters());
    }
  }

  @Test
  void aLateCloseCannotUnbindTheReplacement() {
    var network = new LocalRoutes();
    var a = network.link("orders", "1");
    var b = network.link("orders", "2");
    Transport.Receiver echo = (from, bytes) -> CompletableFuture.completedFuture(bytes);
    var old = a.bind("orders", "1", echo);
    old.close();

    var request = new byte[] {3};
    try (var first = a.bind("orders", "1", echo);
        var second = b.bind("orders", "2", echo)) {
      old.close();
      assertArrayEquals(request, b.send("orders", "2", "1", request).toCompletableFuture().join());

      var unbound = network.link("orders", "1");
      assertThrows(
          CompletionException.class,
          () -> unbound.send("orders", "1", "2", request).toCompletableFuture().join());
    }
  }

  @Test
  void theLauncherChoosesTheSenderAndGroup() {
    var network = new LocalRoutes();
    var a = network.link("orders", "1");
    var b = network.link("orders", "2");
    var other = network.link("returns", "2");
    var request = new byte[] {7};
    assertThrows(
        IllegalArgumentException.class,
        () -> a.bind("orders", "2", (from, bytes) -> CompletableFuture.completedFuture(bytes)));

    try (var sender =
            a.bind("orders", "1", (from, bytes) -> CompletableFuture.completedFuture(bytes));
        var receiver =
            b.bind(
                "orders",
                "2",
                (from, bytes) -> {
                  assertEquals("1", from);
                  return CompletableFuture.completedFuture(bytes);
                });
        var third =
            other.bind(
                "returns",
                "2",
                (from, bytes) -> {
                  throw new AssertionError("Packet crossed groups");
                })) {
      var duplicate = network.link("orders", "2");
      assertThrows(
          IllegalStateException.class,
          () ->
              duplicate.bind(
                  "orders", "2", (from, bytes) -> CompletableFuture.completedFuture(bytes)));
      assertThrows(IllegalArgumentException.class, () -> a.send("orders", "2", "2", request));
      assertThrows(IllegalArgumentException.class, () -> a.send("returns", "1", "2", request));
      assertArrayEquals(request, a.send("orders", "1", "2", request).toCompletableFuture().join());
    }

    try (var sender =
        a.bind("orders", "1", (from, bytes) -> CompletableFuture.completedFuture(bytes))) {
      assertThrows(
          CompletionException.class,
          () -> a.send("orders", "1", "2", request).toCompletableFuture().join());
    }
  }
}
