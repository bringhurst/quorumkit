package org.quorumkit.raft;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;
import static org.quorumkit.raft.ReplicaTest.SUMS;
import static org.quorumkit.raft.ReplicaTest.WAIT;

import java.time.Duration;
import java.util.HashMap;
import java.util.Map;
import java.util.Optional;
import java.util.concurrent.CompletableFuture;
import java.util.function.BooleanSupplier;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.AfterEach;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.Timeout;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.machine.Transition;

/// Alice asks A to add D. Run Bob's request after A admits Alice's and before any replies arrive.
@NullMarked
@Timeout(15)
class VoterRaceTest {
  @FunctionalInterface
  private interface SecondCaller {
    void run(BooleanSupplier firstDone) throws InterruptedException;
  }

  // A pause lets a queued call run ahead of an overdue timer. Advance A's clock without
  // dispatching any events. The packets and D still use the network clock.
  private static final class Owner implements EventLoop {
    private final Timeline clock;
    private long pause;
    private SecondCaller next = ignored -> {};

    Owner(Timeline clock) {
      this.clock = clock;
    }

    @Override
    public long now() {
      return clock.now() + pause;
    }

    @Override
    public void post(Runnable action) {
      clock.post(action);
    }

    @Override
    public Runnable schedule(long at, Runnable action) {
      return clock.schedule(at - pause, action);
    }

    @Override
    public void checkBlocking() {
      clock.checkBlocking();
    }

    @Override
    public <T> T await(CompletableFuture<T> result, long deadline) throws InterruptedException {
      clock.runUntil(clock.now(), result::isDone);

      var caller = next;
      next = ignored -> {};
      caller.run(result::isDone);

      return clock.await(result, deadline - pause);
    }

    @Override
    public void awaitStop(CompletableFuture<Boolean> stopped) {
      clock.awaitStop(stopped);
    }

    @Override
    public void shutdown() {
      clock.shutdown();
    }
  }

  private final SimulatedNetwork network = new SimulatedNetwork();
  private final Owner owner = new Owner(network.clock);
  private final SimulatedNetwork.Channel routes = network.join("fees", 42);
  private final Raft group = Raft.group("fees").transport(routes);
  private final Replica<Long, Long, Long> a =
      Engine.open(group.localPeer("a").bootstrap("a"), SUMS, owner, 42, Optional.empty());
  private final Replica<Long, Long, Long> d =
      Engine.open(group.localPeer("d").joinAsLearner(), SUMS, network.clock, 42, Optional.empty());

  @AfterEach
  void close() {
    a.close();
    d.close();

    a.engine.driver.close();
    d.engine.driver.close();
    routes.leave();
  }

  @Test
  void applicationFinishesAtTheDeadlineBeforeTheCallerWakes() throws InterruptedException {
    StateMachine<Map<Long, Integer>, Long, Integer> payments =
        StateMachine.returningCustomResult(
            Map.of(),
            Codec.int64(),
            (saved, request) -> {
              var previous = saved.get(request);
              if (previous != null) {
                return new Transition<>(saved, previous);
              }

              // Each appointment costs $3. Hold the first callback until Alice's deadline.
              if (saved.isEmpty()) {
                owner.pause += 10;
              }

              var next = new HashMap<>(saved);
              int total = 3 * (saved.size() + 1);
              next.put(request, total);
              return new Transition<>(Map.copyOf(next), total);
            });

    var packets = network.join("appointments", 42);
    var config = Raft.group("appointments").transport(packets).localPeer("a").bootstrap("a");
    var desk = Engine.open(config, payments, owner, 42, Optional.empty());
    try (desk) {
      var leader = desk.awaitLeadership(WAIT);
      assertThrows(
          OutcomeUnknownException.class,
          () -> leader.submitWithPosition(41L, Duration.ofMillis(10)));
      assertEquals(6, leader.submit(42L, WAIT));

      var retry = leader.submitWithPosition(41L, WAIT);
      assertEquals(new CommitPosition("appointments", leader.term(), 4), retry.position());
      assertEquals(3, retry.result());
      assertEquals(Map.of(41L, 3, 42L, 6), desk.readLocal());
    } finally {
      desk.engine.driver.close();
      packets.leave();
    }
  }

  @Test
  void cancelAndAdmitTheSameTargetInOneEvent() throws InterruptedException {
    var leader = a.awaitLeadership(WAIT);
    var original = leader.readMembership(WAIT);

    owner.next =
        aliceDone -> {
          assertTrue(a.status().changingVoters());
          assertFalse(aliceDone.getAsBoolean());
          owner.pause = 10_000;

          var bob = leader.addVoterIfCurrent("d", original, WAIT);
          assertTrue(aliceDone.getAsBoolean());
          assertEquals(3, bob.index());
          assertEquals(0L, d.readAtLeast(bob, WAIT));
        };

    assertThrows(
        OutcomeUnknownException.class,
        () -> leader.addVoterIfCurrent("d", original, Duration.ofSeconds(30)));
  }

  @Test
  void aRefusalAndTwoReadBarriersLeaveTheFirstReceiptAlone() throws InterruptedException {
    var leader = a.awaitLeadership(WAIT);
    var original = leader.readMembership(WAIT);

    owner.next =
        aliceDone -> {
          assertThrows(
              RejectedException.class, () -> leader.addVoterIfCurrent("d", original, WAIT));
          network.advanceTime(Duration.ofMillis(75));

          var joint = leader.readMembership(WAIT);
          assertEquals(2, joint.configurationIndex());
          assertEquals(3, joint.appliedIndex());
          assertEquals(4, a.status().configurationIndex());
          assertFalse(aliceDone.getAsBoolean());

          var pair = leader.readMembership(WAIT);
          assertEquals(4, pair.configurationIndex());
          assertEquals(5, pair.appliedIndex());
          assertTrue(aliceDone.getAsBoolean());
        };

    var alice = leader.addVoterIfCurrent("d", original, WAIT);
    assertEquals(4, alice.index());
  }
}
