package org.quorumkit.raft;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.nio.file.Path;
import java.time.Duration;
import java.util.HashSet;
import java.util.concurrent.CompletionException;
import java.util.concurrent.Executors;
import java.util.concurrent.Future;
import java.util.concurrent.atomic.AtomicReference;
import java.util.stream.IntStream;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.Timeout;
import org.junit.jupiter.api.io.TempDir;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.machine.Transition;

@NullMarked
@Timeout(20)
class ReplicaTest {
  static final Duration WAIT = Duration.ofSeconds(5);
  static final StateMachine<Long, Long, Long> SUMS =
      StateMachine.returningNewState(0L, Codec.int64(), Long::sum).snapshotsWith(Codec.int64());

  @Test
  void readsUseAQuorumWithoutWritingToTheLog() throws InterruptedException {
    var names =
        StateMachine.returningCustomResult(
            "Dave", Codec.utf8(), (before, name) -> new Transition<>(name, before));
    try (var registry = Raft.inMemory("registry").open(names)) {
      var leader = registry.requireLeadership();
      var first = leader.submitWithPosition("鵝");
      assertEquals("Dave", first.result());
      assertEquals(leader.term(), first.position().term());

      assertEquals("鵝", registry.readWithQuorum());
      assertEquals("鵝", leader.readWithQuorum());
      var status = registry.status();
      assertEquals(first.position().index(), status.lastIndex());
      assertEquals(status.lastIndex(), status.commitIndex());
      assertEquals(status.commitIndex(), status.appliedIndex());
      assertThrows(IllegalStateException.class, registry::saveSnapshot);
    }
  }

  @Test
  void eachVirtualThreadGetsItsOwnResult() throws Exception {
    try (var sums = Raft.inMemory("sums").open(SUMS);
        var callers = Executors.newVirtualThreadPerTaskExecutor()) {
      var calls =
          IntStream.range(0, 100).mapToObj(i -> callers.submit(() -> sums.submit(1L))).toList();
      var results = new HashSet<Long>();
      for (Future<Long> call : calls) {
        assertTrue(results.add(call.get()));
      }

      assertEquals(100L, sums.readWithQuorum());
    }
  }

  @Test
  void recoverImageAndLogTail(@TempDir Path data) throws InterruptedException {
    var local = Raft.group("sums").localPeer("a").directory(data);
    CommitPosition position;
    try (var replica = local.bootstrap("a").open(SUMS)) {
      replica.awaitLeadership(WAIT).submit(7L);
      replica.saveSnapshot();
      assertEquals(replica.status().appliedIndex(), replica.status().snapshotIndex());

      position = replica.submitWithPosition(5L).position();
      assertThrows(CompletionException.class, () -> local.open(SUMS));
    }

    assertThrows(CompletionException.class, () -> local.bootstrap("a").open(SUMS));
    assertThrows(CompletionException.class, () -> local.localPeer("b").open(SUMS));
    try (var recovered = local.open(SUMS)) {
      assertEquals(7L, recovered.readLocal());
      assertEquals(12L, recovered.readAtLeast(position, WAIT));
      assertEquals(13L, recovered.submit(1L));
    }
  }

  @Test
  void receiptCannotCrossGroups() throws InterruptedException {
    try (var a = Raft.inMemory("a").open(SUMS);
        var b = Raft.inMemory("b").open(SUMS)) {
      var payment = a.submitWithPosition(7L);
      assertEquals("a", a.group());
      assertEquals(a.group(), payment.position().group());
      assertEquals("b", b.requireLeadership().group());
      assertThrows(IllegalArgumentException.class, () -> b.readAtLeast(payment.position(), WAIT));
    }
  }

  @Test
  void aTransitionCannotCloseItsOwnReplica() throws InterruptedException {
    var close = new AtomicReference<Runnable>(() -> {});
    var machine =
        StateMachine.returningNewState(
            0L,
            Codec.int64(),
            (state, delta) -> {
              assertThrows(IllegalStateException.class, close.get()::run);
              return state + delta;
            });

    try (var replica = Raft.inMemory("sums").open(machine)) {
      close.set(replica::close);
      assertEquals(3L, replica.submit(3L));
      assertEquals(3L, replica.readWithQuorum());
    }

    try (var group = Simulation.group("sums").voters("a").open(machine)) {
      var replica = group.awaitLeader();
      close.set(replica::close);
      assertEquals(3L, replica.submit(3L));
      assertEquals(3L, replica.readWithQuorum());
    }
  }

  @Test
  void stopOnApplicationFailure() throws InterruptedException {
    var broken =
        StateMachine.returningNewState(
            0L,
            Codec.int64(),
            (state, delta) -> {
              throw new IllegalArgumentException("bad command");
            });
    try (var replica = Raft.inMemory("bad").open(broken)) {
      assertThrows(OutcomeUnknownException.class, () -> replica.submit(1L));
      assertThrows(IllegalStateException.class, replica::readLocal);
    }
  }
}
