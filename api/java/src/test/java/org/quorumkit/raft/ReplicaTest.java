package org.quorumkit.raft;

import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertInstanceOf;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardOpenOption;
import java.time.Duration;
import java.util.Arrays;
import java.util.HashSet;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.CompletionException;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.Executors;
import java.util.concurrent.Future;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicInteger;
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
      StateMachine.returningNewState(0L, Codec.int64(), Long::sum)
          .snapshotsWith("sum/1", Codec.int64());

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
    CommitPosition cut;
    try (var replica = local.bootstrap("a").open(SUMS)) {
      cut = replica.awaitLeadership(WAIT).submitWithPosition(7L).position();
      replica.saveSnapshot();
      assertEquals(replica.status().appliedIndex(), replica.status().snapshotIndex());
      var saved = replica.diagnostics();
      assertTrue(saved.lastRestore().isEmpty());
      assertEquals(
          new Diagnostics.Position(cut.term(), cut.index()), saved.log().snapshot().orElseThrow());
      assertEquals(cut.index() + 1, saved.log().firstIndex());

      position = replica.submitWithPosition(5L).position();
      assertThrows(CompletionException.class, () -> local.open(SUMS));
    }

    assertThrows(CompletionException.class, () -> local.bootstrap("a").open(SUMS));
    assertThrows(CompletionException.class, () -> local.localPeer("b").open(SUMS));
    try (var recovered = local.open(SUMS)) {
      assertEquals(7L, recovered.readLocal());
      var loaded = recovered.diagnostics();
      assertEquals(cut, loaded.lastRestore().orElseThrow());
      assertEquals(cut, loaded.lastUpdate().orElseThrow());
      assertEquals(
          new Diagnostics.Position(position.term(), position.index()),
          loaded.log().tip().orElseThrow());
      assertEquals(cut.index(), loaded.log().committed());
      assertEquals(12L, recovered.readAtLeast(position, WAIT));
      var replayed = recovered.diagnostics();
      assertFalse(replayed.stopped() || replayed.needsDrain());
      assertEquals(cut, replayed.lastRestore().orElseThrow());
      assertEquals(position, replayed.lastUpdate().orElseThrow());
      assertEquals(cut, loaded.lastUpdate().orElseThrow());
      assertEquals(13L, recovered.submit(1L));
    }
  }

  @Test
  void rejectOversizedCommandBeforeAdmission() throws InterruptedException {
    var codec = Codec.<Integer>of(size -> new byte[size], bytes -> bytes.length);
    var totals = StateMachine.returningNewState(0, codec, Integer::sum);
    try (var a = Raft.inMemory("fees").open(totals)) {
      long before = a.status().lastIndex();
      var failure = assertThrows(RejectedException.class, () -> a.submit(64 * 1024 * 1024 + 1));
      assertEquals("Raft command: 67108865 bytes, limit 67108864", failure.getMessage());
      assertEquals(before, a.status().lastIndex());
      assertEquals(7, a.submit(7));
      assertEquals(before + 1, a.status().lastIndex());
    }
  }

  @Test
  void snapshotStateSizes(@TempDir Path data) throws InterruptedException {
    int limit = 64 * 1024 * 1024;
    var bytes = new AtomicInteger();
    var codec =
        Codec.<Long>of(
            total -> {
              var state = new byte[bytes.get()];
              Arrays.fill(state, total.byteValue());
              return state;
            },
            state -> {
              assertEquals(limit, state.length);
              for (byte value : state) {
                if (value != 3) {
                  throw new AssertionError("The saved book changed");
                }
              }
              return 3L;
            });
    var book = SUMS.snapshotsWith("totals/1", codec);
    var local = Raft.group("fees").localPeer("a").directory(data);
    CommitPosition last;
    try (var replica = local.bootstrap("a").open(book)) {
      var leader = replica.awaitLeadership(WAIT);
      for (int size : new int[] {0, 1, limit - 1, limit}) {
        bytes.set(size);
        replica.saveSnapshot();
        leader.submit(1L, WAIT);
      }
      assertEquals(4, replica.status().snapshotIndex());
      var saves = replica.takeSnapshotSaves();
      assertEquals(4, saves.records().size());
      assertEquals(0, saves.dropped());
      var lastSave = saves.records().getLast();
      assertEquals(SnapshotSave.Result.COMPLETE, lastSave.result());
      assertEquals(4, lastSave.cut().orElseThrow().index());
      assertEquals(limit, lastSave.stateBytes());
      assertTrue(lastSave.imageBytes() > lastSave.stateBytes());
      assertTrue(lastSave.elapsed().compareTo(lastSave.encode().plus(lastSave.publish())) >= 0);
      assertEquals(lastSave, replica.latestSnapshotSave().orElseThrow());
      assertTrue(replica.takeSnapshotSaves().records().isEmpty());
      last = leader.submitWithPosition(1L, WAIT).position();
      assertEquals(6, last.index());
    }

    try (var reopened = local.open(book)) {
      assertEquals(3L, reopened.readLocal());
      assertEquals(5L, reopened.readAtLeast(last, WAIT));
      assertEquals(last, reopened.lastUpdate().orElseThrow());
    }
  }

  @Test
  void rejectSnapshotTooLargeForALearner(@TempDir Path data)
      throws IOException, InterruptedException {
    var local = Raft.group("fees").localPeer("a").directory(data);
    var image = data.resolve("quorumkit/image");
    var first = data.resolve("quorumkit/log/log_meta");
    CommitPosition last;

    // Leave one small snapshot and a newer fee. A later encoding can
    // grow beyond the size a learner can receive in a single packet.
    var bytes = new AtomicInteger(1);
    var codec =
        Codec.<Long>of(
            total -> {
              var state = new byte[bytes.get()];
              state[0] = total.byteValue();
              return state;
            },
            state -> (long) state[0]);
    var book = SUMS.snapshotsWith("padded/1", codec);
    try (var replica = local.bootstrap("a").open(book)) {
      var cut = replica.awaitLeadership(WAIT).submitWithPosition(7L).position();
      replica.saveSnapshot();
      var saved = Files.readAllBytes(image);
      var marker = Files.readAllBytes(first);
      var next = replica.submitWithPosition(2L).position();

      for (int size : new int[] {64 * 1024 * 1024 + 1, 68 * 1024 * 1024}) {
        bytes.set(size);
        var failure = assertThrows(RejectedException.class, replica::saveSnapshot);
        assertEquals("Snapshot state: " + size + " bytes, limit 67108864", failure.getMessage());
        var refused = replica.latestSnapshotSave().orElseThrow();
        assertEquals(SnapshotSave.Result.TOO_LARGE, refused.result());
        assertEquals(size, refused.stateBytes());
        assertTrue(refused.cut().isEmpty());
        assertEquals(cut.index(), replica.status().snapshotIndex());
        assertEquals(next, replica.lastUpdate().orElseThrow());
        assertEquals(9L, replica.readLocal());
        assertArrayEquals(saved, Files.readAllBytes(image));
        assertArrayEquals(marker, Files.readAllBytes(first));
      }

      last = replica.submitWithPosition(1L).position();
      assertEquals(next.index() + 1, last.index());
    }

    try (var reopened = local.open(book)) {
      assertEquals(7L, reopened.readLocal());
      assertEquals(10L, reopened.readAtLeast(last, WAIT));
      assertEquals(last, reopened.lastUpdate().orElseThrow());
    }
  }

  @Test
  void rejectDamageBeforeReplayingTheFee(@TempDir Path data)
      throws IOException, InterruptedException {
    var local = Raft.group("fees").localPeer("a").directory(data);
    var image = data.resolve("quorumkit/image");
    CommitPosition fee;
    try (var replica = local.bootstrap("a").open(SUMS)) {
      replica.awaitLeadership(WAIT).submit(7L);
      replica.saveSnapshot();
      fee = replica.submitWithPosition(2L).position();
    }

    var other = SUMS.snapshotsWith("sum/2", Codec.int64());
    assertThrows(CompletionException.class, () -> local.open(other));
    var original = Files.readAllBytes(image);
    var damaged = original.clone();
    // The last four bytes hold the checksum. Change the total from 7 to 6.
    damaged[damaged.length - 5] ^= 1;
    Files.write(image, damaged);
    assertThrows(CompletionException.class, () -> local.open(SUMS));
    assertArrayEquals(damaged, Files.readAllBytes(image));

    Files.write(image, original);
    var tail = data.resolve("quorumkit/log/log_inprogress_00000000000000000003");
    var complete = Files.readAllBytes(tail);
    Files.write(tail, new byte[] {1}, StandardOpenOption.APPEND);
    var torn = Files.readAllBytes(tail);

    // A matching format and checksum still need a working reader. Refuse
    // the candidate before log recovery gets a chance to trim the tail.
    var broken =
        SUMS.snapshotsWith(
            "sum/1",
            Codec.of(
                Codec.int64()::encode,
                bytes -> {
                  throw new IllegalArgumentException("Unknown fee");
                }));
    var failure = assertThrows(CompletionException.class, () -> local.open(broken));
    var rejected = assertInstanceOf(IllegalArgumentException.class, failure.getCause());
    assertEquals("Unknown fee", rejected.getMessage());
    assertArrayEquals(torn, Files.readAllBytes(tail));

    try (var replica = local.open(SUMS)) {
      assertArrayEquals(complete, Files.readAllBytes(tail));
      assertEquals(7L, replica.readLocal());
      assertEquals(9L, replica.readAtLeast(fee, WAIT));
      assertEquals(fee, replica.lastUpdate().orElseThrow());
    }
  }

  @Test
  void aPositionCannotCrossGroups() throws InterruptedException {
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
  void rejectInvalidPositionsFromAnotherProcess() {
    assertThrows(IllegalArgumentException.class, () -> new CommitPosition("", 1, 1));
    assertThrows(IllegalArgumentException.class, () -> new CommitPosition("fees", 0, 1));
    assertThrows(IllegalArgumentException.class, () -> new CommitPosition("fees", 1, -1));
  }

  @Test
  void checkTheTermAtTheSnapshotAndInTheLog() throws InterruptedException {
    try (var a = Raft.inMemory("fees").open(SUMS)) {
      var first = a.submitWithPosition(2L).position();
      var cut = a.submitWithPosition(3L).position();
      a.saveSnapshot();
      var last = a.submitWithPosition(7L).position();

      // Another process can send the right index with the wrong term.
      // Only the term at the cut and those after it survive compaction.
      for (var position : new CommitPosition[] {cut, last}) {
        var wrong = new CommitPosition("fees", position.term() + 1, position.index());
        assertThrows(IllegalArgumentException.class, () -> a.readAtLeast(wrong, WAIT));
      }

      assertEquals(12L, a.readAtLeast(first, WAIT));
      assertEquals(12L, a.readAtLeast(cut, WAIT));
      assertEquals(12L, a.readAtLeast(last, WAIT));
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
  void reportLastUpdateAfterFailedSnapshot(@TempDir Path data)
      throws IOException, InterruptedException {
    var group = Raft.group("fees").localPeer("a").directory(data);
    try (var replica = group.bootstrap("a").open(SUMS)) {
      var first = replica.awaitLeadership(WAIT).submitWithPosition(3L);
      Files.createDirectory(data.resolve("quorumkit/image"));
      assertThrows(IllegalStateException.class, replica::saveSnapshot);
      assertThrows(IllegalStateException.class, replica::readLocal);
      var failed = replica.diagnostics();
      assertTrue(failed.stopped());
      assertTrue(failed.log().snapshot().isEmpty());
      assertEquals(first.position(), failed.lastUpdate().orElseThrow());
      var save = replica.latestSnapshotSave().orElseThrow();
      assertEquals(SnapshotSave.Result.UNCHANGED, save.result());
      assertEquals(first.position().index(), save.cut().orElseThrow().index());
      assertEquals(save, replica.takeSnapshotSaves().records().getFirst());
      assertEquals(save, replica.latestSnapshotSave().orElseThrow());
    }
  }

  @Test
  void stalledSnapshotReader() throws Exception {
    var a = Raft.inMemory("fees").open(SUMS);
    try (a) {
      assertTrue(a.latestSnapshotSave().isEmpty());
      a.submit(7L);
      a.saveSnapshot();
      for (int i = 0; i < 18; ++i) {
        assertThrows(RejectedException.class, a::saveSnapshot);
      }
      a.submit(2L);
      a.saveSnapshot();
      assertEquals(9L, a.readWithQuorum());
    }

    // Two readers take the final batch after close. Only one owns the 16
    // records and the drop count. Both can still read the last save.
    try (var readers = Executors.newVirtualThreadPerTaskExecutor()) {
      var first = readers.submit(a::takeSnapshotSaves);
      var second = readers.submit(a::takeSnapshotSaves);
      var batch = first.get().records().isEmpty() ? second.get() : first.get();
      assertEquals(16, first.get().records().size() + second.get().records().size());
      assertEquals(4, first.get().dropped() + second.get().dropped());
      assertEquals(16, batch.records().size());
      assertEquals(4, batch.dropped());
      assertEquals(2, batch.records().getFirst().cut().orElseThrow().index());
      assertEquals(SnapshotSave.Result.REFUSED, batch.records().getLast().result());
      assertThrows(UnsupportedOperationException.class, batch.records()::clear);
    }
    assertEquals(3, a.latestSnapshotSave().orElseThrow().cut().orElseThrow().index());
    assertTrue(a.takeSnapshotSaves().records().isEmpty());
  }

  @Test
  void closeJoinsAnOwnerAlreadyStopping() throws InterruptedException {
    var loop = new EventLoop.Live("a");
    var stopped = new CompletableFuture<Boolean>();
    var closing = new CountDownLatch(1);
    var release = new CountDownLatch(1);
    var calls = new AtomicInteger();
    loop.post(() -> {
      loop.shutdown();
      closing.countDown();
      try {
        release.await();
        stopped.complete(true);
      } catch (InterruptedException interrupted) {
        Thread.currentThread().interrupt();
        stopped.completeExceptionally(interrupted);
      }
    });

    try {
      // Close decided to post, then the failed application shut down
      // the executor before the request reached its queue.
      assertTrue(closing.await(WAIT.toMillis(), TimeUnit.MILLISECONDS));
      loop.postStop(calls::incrementAndGet);
      assertThrows(IllegalStateException.class, () -> loop.post(calls::incrementAndGet));
      assertFalse(stopped.isDone());
    } finally {
      release.countDown();
    }
    loop.awaitStop(stopped);
    assertEquals(0, calls.get());
  }

  @Test
  void stopAboveSnapshot(@TempDir Path data) throws InterruptedException {
    var group = Raft.group("fees").localPeer("a").directory(data);
    CommitPosition cut;
    CommitPosition first;
    CommitPosition second;
    try (var a = group.bootstrap("a").open(SUMS)) {
      var leader = a.awaitLeadership(WAIT);
      cut = leader.submitWithPosition(7L).position();
      a.saveSnapshot();
      first = leader.submitWithPosition(2L).position();
      second = leader.submitWithPosition(1L).position();
    }

    // Both commands arrive in one election event. A failed application must leave
    // the original position of the last callback that returned on this open.
    for (long refuse : new long[] {2, 1}) {
      var failed = new CountDownLatch(1);
      var broken =
          StateMachine.returningNewState(
                  0L,
                  Codec.int64(),
                  (total, fee) -> {
                    if (fee == refuse) {
                      failed.countDown();
                      throw new IllegalArgumentException("Cannot load fee");
                    }
                    return total + fee;
                  })
              .snapshotsWith("sum/1", Codec.int64());
      var a = group.open(broken);
      try (a) {
        assertTrue(failed.await(WAIT.toMillis(), TimeUnit.MILLISECONDS));
      }

      var view = a.diagnostics();
      assertTrue(view.stopped() && view.needsDrain());
      assertTrue(view.log().applied() >= second.index());
      assertEquals(cut, view.lastRestore().orElseThrow());
      assertEquals(refuse == 2 ? cut : first, view.lastUpdate().orElseThrow());
      assertEquals(view.lastUpdate(), a.lastUpdate());
    }

    try (var back = group.open(SUMS)) {
      assertEquals(10L, back.readAtLeast(second, WAIT));
      assertEquals(second, back.lastUpdate().orElseThrow());
    }
  }

  @Test
  void stopOnApplicationFailure() throws InterruptedException {
    var broken =
        StateMachine.returningNewState(
            0L,
            Codec.int64(),
            (state, delta) -> {
              if (delta < 0) {
                throw new IllegalArgumentException("bad command");
              }
              return state + delta;
            });

    try (var replica = Raft.inMemory("fees").open(broken)) {
      assertTrue(replica.lastUpdate().isEmpty());
      var first = replica.submitWithPosition(3L);
      assertThrows(OutcomeUnknownException.class, () -> replica.submit(-1L));
      assertThrows(IllegalStateException.class, replica::readLocal);
      assertEquals("fees", replica.group());
      assertEquals(first.position(), replica.lastUpdate().orElseThrow());
      var failed = replica.diagnostics();
      assertTrue(failed.stopped() && failed.needsDrain());
      assertEquals(first.position().index() + 1, failed.log().applied());
      assertEquals(first.position(), failed.lastUpdate().orElseThrow());
    }
  }
}
