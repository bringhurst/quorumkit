package org.quorumkit.raft;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;
import static org.quorumkit.raft.ReplicaTest.SUMS;
import static org.quorumkit.raft.ReplicaTest.WAIT;

import java.time.Duration;
import java.util.Optional;
import java.util.concurrent.CompletableFuture;
import java.util.function.BooleanSupplier;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.AfterEach;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.Timeout;

/// Ada asks A to add D. Run Bo's request after A admits Ada's and before any replies arrive.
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
  private final SimulatedNetwork.Channel routes = network.join("orders", 42);
  private final Raft group = Raft.group("orders").transport(routes);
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
  void cancelAndAdmitTheSameTargetInOneEvent() throws InterruptedException {
    var leader = a.awaitLeadership(WAIT);
    var original = leader.readMembership(WAIT);

    owner.next =
        adaDone -> {
          assertTrue(a.status().changingVoters());
          assertFalse(adaDone.getAsBoolean());
          owner.pause = 10_000;

          var bo = leader.addVoterIfCurrent("d", original, WAIT);
          assertTrue(adaDone.getAsBoolean());
          assertEquals(3, bo.index());
          assertEquals(0L, d.readAtLeast(bo, WAIT));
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
        adaDone -> {
          assertThrows(
              RejectedException.class, () -> leader.addVoterIfCurrent("d", original, WAIT));
          network.advanceTime(Duration.ofMillis(75));

          var joint = leader.readMembership(WAIT);
          assertEquals(2, joint.configurationIndex());
          assertEquals(3, joint.appliedIndex());
          assertEquals(4, a.status().configurationIndex());
          assertFalse(adaDone.getAsBoolean());

          var pair = leader.readMembership(WAIT);
          assertEquals(4, pair.configurationIndex());
          assertEquals(5, pair.appliedIndex());
          assertTrue(adaDone.getAsBoolean());
        };

    var ada = leader.addVoterIfCurrent("d", original, WAIT);
    assertEquals(4, ada.index());
  }
}
