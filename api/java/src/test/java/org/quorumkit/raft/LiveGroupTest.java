package org.quorumkit.raft;

import static org.junit.jupiter.api.Assertions.assertEquals;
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
