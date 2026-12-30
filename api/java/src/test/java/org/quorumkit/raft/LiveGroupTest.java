package org.quorumkit.raft;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertInstanceOf;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertThrowsExactly;
import static org.junit.jupiter.api.Assertions.assertTrue;
import static org.quorumkit.raft.ReplicaTest.SUMS;
import static org.quorumkit.raft.ReplicaTest.WAIT;

import java.nio.file.Path;
import java.util.List;
import java.util.Map;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.CompletionException;
import java.util.concurrent.CompletionStage;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.Executors;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.Timeout;
import org.junit.jupiter.api.io.TempDir;

@NullMarked
@Timeout(30)
class LiveGroupTest {
  private static final class Network implements Transport {
    private final Map<String, Receiver> routes = new ConcurrentHashMap<>();
    private final CompletableFuture<byte[]> first = new CompletableFuture<>();

    @Override
    public Registration bind(String group, String peer, Receiver receiver) {
      routes.put(peer, receiver);
      return () -> routes.remove(peer, receiver);
    }

    @Override
    public CompletionStage<byte[]> send(String group, String from, String to, byte[] request) {
      first.complete(request);
      var receiver = routes.get(to);
      if (receiver == null) {
        return CompletableFuture.failedFuture(new IllegalStateException("Peer offline"));
      }

      return receiver.receive(from, request);
    }
  }

  @Test
  void threeOwnerThreadsExchangePacketsAndReleaseTheirRoutes(@TempDir Path data)
      throws InterruptedException {
    var network = new Network();
    var local = Raft.group("sums").transport(network);
    try (var a = local.localPeer("a").directory(data.resolve("a")).bootstrap("a").open(SUMS);
        var b = local.localPeer("b").directory(data.resolve("b")).joinAsLearner().open(SUMS);
        var c = local.localPeer("c").directory(data.resolve("c")).joinAsLearner().open(SUMS)) {
      var leader = a.awaitLeadership(WAIT);
      var initial = leader.readMembership(WAIT);
      leader.addVoter("b", WAIT);
      assertThrows(RejectedException.class, () -> leader.addVoterIfCurrent("c", initial, WAIT));

      var pair = leader.readMembership(WAIT);
      var added = leader.addVoterIfCurrent("c", pair, WAIT);
      assertEquals(0L, c.readAtLeast(added, WAIT));

      var three = leader.readMembership(WAIT);
      assertEquals(List.of("a", "b", "c"), three.voters());
      assertEquals(added.index(), three.configurationIndex());

      var packet = network.first.join();
      assertThrows(
          CompletionException.class,
          () -> network.send("sums", "c", "b", packet).toCompletableFuture().join());
      assertThrows(
          CompletionException.class,
          () -> network.send("sums", "a", "b", new byte[0]).toCompletableFuture().join());

      var write = leader.submitWithPosition(3L);
      assertEquals(3L, b.readAtLeast(write.position(), WAIT));
      assertEquals(3L, c.readAtLeast(write.position(), WAIT));
      assertEquals(3L, a.readWithQuorum());
    }

    assertTrue(network.routes.isEmpty());
  }

  @Test
  void onlyTheClosedStoreCanRetireAfterRemoval(@TempDir Path data) throws InterruptedException {
    var network = new Network();
    var fees = Raft.group("fees").transport(network);
    var front = fees.localPeer("a").directory(data.resolve("a"));
    var north = fees.localPeer("b").directory(data.resolve("b"));
    try (var a = front.bootstrap("a").open(SUMS)) {
      var leader = a.awaitLeadership(WAIT);
      var first = leader.readMembership(WAIT);
      Membership removed;
      try (var b = north.joinAsLearner().open(SUMS)) {
        leader.addVoter("b", WAIT);
        var payment = leader.submitWithPosition(3L, WAIT);
        assertEquals(3L, b.readAtLeast(payment.position(), WAIT));

        leader.removeVoter("b", WAIT);
        removed = leader.readMembership(WAIT);
        assertThrowsExactly(IllegalStateException.class, () -> north.retire(removed));
      }

      // The same voter list before B joined cannot authorize retirement.
      assertEquals(first.voters(), removed.voters());
      assertThrowsExactly(StaleMembershipException.class, () -> north.retire(first));
      assertThrowsExactly(StaleMembershipException.class, () -> front.retire(removed));
      var other = Raft.group("other").localPeer("b").directory(data.resolve("b"));
      assertThrowsExactly(IllegalArgumentException.class, () -> other.retire(removed));

      north.retire(removed);
      north.retire(removed);
      var failure = assertThrows(CompletionException.class, () -> north.open(SUMS));
      var cause = assertInstanceOf(IllegalStateException.class, failure.getCause());
      assertEquals("Replica store has been retired", cause.getMessage());
      assertEquals(5L, leader.submit(2L, WAIT));
    }

    assertTrue(network.routes.isEmpty());
  }

  @Test
  void handingTheGroupToTheCurrentLeaderCannotStartAnElection() throws InterruptedException {
    try (var front = Raft.inMemory("fees").open(SUMS)) {
      var leader = front.awaitLeadership(WAIT);
      assertThrowsExactly(
          IllegalArgumentException.class, () -> leader.transferTo(front.localPeer(), WAIT));

      assertEquals(leader.term(), front.requireLeadership().term());
      assertEquals(3L, leader.submit(3L, WAIT));
    }
  }

  @Test
  void theFirstHandleCannotChargeAnotherFeeWhenLeadershipReturns(@TempDir Path data)
      throws InterruptedException {
    var network = new Network();
    var fees = Raft.group("fees").transport(network);
    try (var front = fees.localPeer("a").directory(data.resolve("a")).bootstrap("a").open(SUMS);
        var north = fees.localPeer("b").directory(data.resolve("b")).joinAsLearner().open(SUMS)) {
      var first = front.awaitLeadership(WAIT);
      first.addVoter("b", WAIT);
      var payment = first.submitWithPosition(3L, WAIT);
      assertEquals(3L, north.readAtLeast(payment.position(), WAIT));

      first.transferTo("b", WAIT);
      var second = north.awaitLeadership(WAIT);
      assertTrue(second.term() > first.term());
      assertEquals(5L, second.submit(2L, WAIT));

      // The same process leads again. Its old handle must fail before
      // the driver can reserve a position for a duplicate charge.
      second.transferTo("a", WAIT);
      var current = front.awaitLeadership(WAIT);
      assertTrue(current.term() > second.term());
      var before = current.readMembership(WAIT);
      assertThrows(NotLeaderException.class, () -> first.transferTo("a", WAIT));
      assertThrows(NotLeaderException.class, () -> first.submit(3L, WAIT));
      assertEquals(before, current.readMembership(WAIT));
      assertEquals(5L, current.readWithQuorum(WAIT));
    }
  }

  @Test
  void interruptPromotionWhenTheFirstProbeLeaves(@TempDir Path data) throws Exception {
    var network = new Network();
    var local = Raft.group("sums").transport(network).localPeer("a").directory(data);
    try (var a = local.bootstrap("a").open(SUMS);
        var callers = Executors.newVirtualThreadPerTaskExecutor()) {
      var leader = a.awaitLeadership(WAIT);
      var approved = leader.readMembership(WAIT);

      var change =
          callers.submit(() -> {
            var caller = Thread.currentThread();
            var interrupted = network.first.thenRun(caller::interrupt);

            assertThrowsExactly(
                InterruptedWriteException.class,
                () -> leader.addVoterIfCurrent("b", approved, WAIT));
            interrupted.join();
            return caller.isInterrupted();
          });

      assertTrue(change.get());
      assertEquals(List.of("a"), leader.readMembership(WAIT).voters());
    }
  }
}
