package org.quorumkit.raft;

import static java.util.concurrent.TimeUnit.SECONDS;
import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertInstanceOf;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;
import static org.junit.jupiter.api.Assumptions.assumeTrue;

import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.attribute.PosixFilePermissions;
import java.time.Duration;
import java.util.Optional;
import java.util.concurrent.ArrayBlockingQueue;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.ExecutionException;
import java.util.concurrent.Executors;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;

/// A has already applied 9. The last published image still ends at 7. Which cut reaches the queue?
@NullMarked
final class BackupTest {
  private static final StateMachine<Long, Long, Long> SUMS =
      StateMachine.returningNewState(0L, Codec.int64(), Long::sum)
          .snapshotsWith("sum/1", Codec.int64());
  private static final boolean ENABLED = Boolean.getBoolean("quorumkit.backup");

  private static Backup request(Path root) throws Exception {
    var privateDirectory =
        PosixFilePermissions.asFileAttribute(PosixFilePermissions.fromString("rwx------"));
    var spool = Files.createDirectory(root.resolve("queue"), privateDirectory);
    return new Backup(spool, "registry-2026", "morning", 2, 256L << 20, 64L << 20);
  }

  @Test
  void exportThePublishedCut(@TempDir Path root) throws Exception {
    var request = request(root);
    var disk = root.resolve("office");
    var group = Raft.group("fees").localPeer("a").directory(disk);
    try (var worker = Executors.newSingleThreadExecutor();
        var replica = group.bootstrap("a").open(SUMS)) {
      var leader = replica.awaitLeadership(Duration.ofSeconds(5));
      var before = replica.exportSnapshot(request, worker).toCompletableFuture();
      if (!ENABLED) {
        var failure = assertThrows(ExecutionException.class, () -> before.get(5, SECONDS));
        assertInstanceOf(UnsupportedOperationException.class, failure.getCause());
        assertFalse(Files.exists(request.spool().resolve("morning")));
        return;
      }
      assertEquals(Optional.empty(), before.get(5, SECONDS));

      var first = leader.submitWithPosition(7L).position();
      replica.saveSnapshot();
      var image = Files.readAllBytes(disk.resolve("quorumkit/image"));
      assertEquals(9L, leader.submit(2L));
      var saved = replica.exportSnapshot(request, worker).toCompletableFuture().get(5, SECONDS);
      assertEquals(Optional.of(first), saved);
      assertArrayEquals(image, Files.readAllBytes(request.spool().resolve("morning/image")));
      assertTrue(Files.isRegularFile(request.spool().resolve("morning/ready")));

      var duplicate = replica.exportSnapshot(request, worker).toCompletableFuture();
      assertThrows(ExecutionException.class, () -> duplicate.get(5, SECONDS));
      assertEquals(10L, leader.submit(1L));
    }
  }

  @Test
  void releaseAReservationWhileSelectionWaits(@TempDir Path root) throws Exception {
    assumeTrue(ENABLED);
    var request = request(root);
    var applying = new CountDownLatch(1);
    var resume = new CountDownLatch(1);
    var book =
        StateMachine.returningNewState(
                0L,
                Codec.int64(),
                (total, fee) -> {
                  if (fee == 2L) {
                    applying.countDown();
                    try {
                      assertTrue(resume.await(5, SECONDS));
                    } catch (InterruptedException interrupted) {
                      Thread.currentThread().interrupt();
                      throw new AssertionError(interrupted);
                    }
                  }
                  return total + fee;
                })
            .snapshotsWith("sum/1", Codec.int64());
    var group =
        Raft.group("fees")
            .localPeer("a")
            .directory(root.resolve("office"))
            .requestTimeout(Duration.ofMillis(500));
    try (var worker = Executors.newSingleThreadExecutor();
        var caller = Executors.newVirtualThreadPerTaskExecutor();
        var replica = group.bootstrap("a").open(book)) {
      var leader = replica.awaitLeadership(Duration.ofSeconds(5));
      var first = leader.submitWithPosition(7L).position();
      replica.saveSnapshot();
      var fee = caller.submit(() -> leader.submit(2L, Duration.ofSeconds(5)));
      try {
        assertTrue(applying.await(3, SECONDS));
        var copy = replica.exportSnapshot(request, worker).toCompletableFuture();
        var failure = assertThrows(ExecutionException.class, () -> copy.get(3, SECONDS));
        assertInstanceOf(RequestTimeoutException.class, failure.getCause());
      } finally {
        resume.countDown();
      }

      // The old selection is still queued behind the fee. It cannot
      // borrow the closed job or take the new reservation's ticket.
      assertEquals(9L, fee.get(5, SECONDS));
      var next = replica.exportSnapshot(request, worker).toCompletableFuture().get(5, SECONDS);
      assertEquals(Optional.of(first), next);
    }
  }

  @Test
  void closeBeforeWorkerStarts(@TempDir Path root) throws Exception {
    assumeTrue(ENABLED);
    var request = request(root);
    var group = Raft.group("fees").localPeer("a").directory(root.resolve("office"));
    var waiting = new ArrayBlockingQueue<Runnable>(1);
    CompletableFuture<Optional<CommitPosition>> queued;
    try (var replica = group.bootstrap("a").open(SUMS)) {
      var leader = replica.awaitLeadership(Duration.ofSeconds(5));
      assertEquals(7L, leader.submit(7L));
      replica.saveSnapshot();
      queued = replica.exportSnapshot(request, waiting::add).toCompletableFuture();
      assertFalse(queued.isDone());
    }
    waiting.remove().run();
    assertThrows(ExecutionException.class, () -> queued.get(5, SECONDS));
    assertFalse(Files.exists(request.spool().resolve("morning")));
  }
}
