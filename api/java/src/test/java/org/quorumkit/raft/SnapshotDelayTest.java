package org.quorumkit.raft;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertInstanceOf;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;
import static org.quorumkit.raft.ReplicaTest.SUMS;
import static org.quorumkit.raft.ReplicaTest.WAIT;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.time.Duration;
import java.util.Map;
import java.util.Optional;
import java.util.OptionalLong;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.CompletionException;
import java.util.concurrent.CompletionStage;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.atomic.AtomicReference;
import java.util.function.Consumer;
import java.util.function.UnaryOperator;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.Timeout;
import org.junit.jupiter.api.io.TempDir;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;

/// A saves 7, then adds 2. Can B join if the snapshot takes longer than a heartbeat round trip?
@NullMarked
@Timeout(20)
class SnapshotDelayTest {
  private static final int IMAGE_BYTES = 1024 * 1024;
  private static final Duration PROMOTION = Duration.ofMillis(2050);

  // Only the image is this large. Keep every ordinary packet on a fast route.
  private static final class Link implements Transport {
    private final Map<String, Receiver> routes = new ConcurrentHashMap<>();
    private final Consumer<Runnable> delay;
    private final Consumer<Runnable> firstReply;
    private final AtomicInteger offers = new AtomicInteger();
    private final AtomicInteger restores = new AtomicInteger();
    private UnaryOperator<byte[]> firstAnswer = UnaryOperator.identity();

    Link(Consumer<Runnable> delay) {
      this(delay, Runnable::run);
    }

    Link(Consumer<Runnable> delay, Consumer<Runnable> firstReply) {
      this.delay = delay;
      this.firstReply = firstReply;
    }

    StateMachine<Long, Long, Long> book() {
      return SUMS.snapshotsWith(
          "large-sum/1",
          Codec.of(
              value -> {
                var image = new byte[IMAGE_BYTES];
                image[0] = value.byteValue();
                return image;
              },
              image -> {
                restores.incrementAndGet();
                return (long) image[0];
              }));
    }

    @Override
    public Registration bind(String group, String local, Receiver receiver) {
      routes.put(local, receiver);
      return () -> routes.remove(local, receiver);
    }

    @Override
    public CompletionStage<byte[]> send(String group, String from, String to, byte[] request) {
      var receiver = routes.get(to);
      if (receiver == null) {
        return CompletableFuture.failedFuture(new IllegalStateException("Peer stopped"));
      }
      if (request.length < IMAGE_BYTES) {
        return receiver.receive(from, request);
      }

      int offer = offers.incrementAndGet();
      var ready = new CompletableFuture<Boolean>();
      delay.accept(() -> ready.complete(true));
      var reply = ready.thenCompose(ignored -> receiver.receive(from, request));
      return offer == 1 ? reply.thenApplyAsync(firstAnswer, firstReply::accept) : reply;
    }
  }

  private static CommitPosition promote(
      Replica<Long, Long, Long> a, Replica<Long, Long, Long> b, Link link)
      throws InterruptedException {
    var leader = a.awaitLeadership(WAIT);
    var cut = leader.submitWithPosition(7L).position();
    a.saveSnapshot();
    var fee = leader.submitWithPosition(2L).position();

    var added = leader.addVoter("b", PROMOTION);
    assertEquals(9L, b.readAtLeast(added, WAIT));
    assertEquals(cut.index(), b.status().snapshotIndex());
    assertEquals(fee, b.lastUpdate().orElseThrow());
    var active = b.diagnostics();
    assertTrue(active.image().isEmpty());
    assertEquals(cut, active.lastRestore().orElseThrow());
    assertEquals(fee, active.lastUpdate().orElseThrow());
    assertEquals(1, link.restores.get());

    var seen = b.installations();
    assertEquals(1, seen.validated());
    assertEquals(1, seen.published());
    assertEquals(1, seen.ready());
    assertEquals(1, seen.activated());
    assertEquals(0, seen.reopened());
    assertEquals(new Diagnostics.Position(cut.term(), cut.index()), seen.latest().orElseThrow());
    assertEquals(seen.latest(), seen.edit().cut());
    assertEquals(1, seen.edit().firstIndex().orElseThrow());
    assertEquals(Installations.Publication.PUBLISHED, seen.edit().publication());
    assertEquals(Installations.Suffix.DISCARD, seen.edit().suffix());
    assertEquals(Installations.Step.LOAD_RETURNED, seen.edit().through());
    assertEquals(0, a.installations().offers());
    return added;
  }

  @Test
  void rejectOversizedRequestsBeforeQueueing() throws InterruptedException {
    var clock = new Timeline();
    var link = new Link(Runnable::run);
    var group = Raft.group("fees").transport(link).localPeer("a").bootstrap("a");
    var a = Engine.open(group, SUMS, clock, 42, Optional.empty());
    try (a) {
      var target = link.routes.get("a");
      if (target == null) {
        throw new AssertionError("A did not bind its route");
      }

      var before = a.status();
      var request = new byte[68 * 1024 * 1024 + 1];
      var refused = target.receive("b", request).toCompletableFuture();
      // The virtual clock has not dispatched an event. The owner still has its original view.
      assertTrue(refused.isCompletedExceptionally());
      var failure = assertThrows(CompletionException.class, refused::join);
      var reason = assertInstanceOf(RejectedException.class, failure.getCause());
      assertEquals("Raft request: 71303169 bytes, limit 71303168", reason.getMessage());
      assertTrue(
          target
              .receive("é".repeat(129), new byte[0])
              .toCompletableFuture()
              .isCompletedExceptionally());
      assertEquals(before, a.status());
      assertEquals(7L, a.awaitLeadership(WAIT).submit(7L));
    } finally {
      a.engine.driver.close();
      clock.shutdown();
    }
  }

  @Test
  void crossTheOrdinaryCallDeadline() throws InterruptedException {
    for (int delay : new int[] {100, 299, 300, 301, 350}) {
      var clock = new Timeline();
      var link = new Link(action -> clock.schedule(clock.now() + delay, action));
      var group = Raft.group("fees").transport(link);
      var a =
          Engine.open(
              group.localPeer("a").bootstrap("a"), link.book(), clock, 42, Optional.empty());
      var b =
          Engine.open(
              group.localPeer("b").joinAsLearner(), link.book(), clock, 42, Optional.empty());
      try (a;
          b) {
        promote(a, b, link);
        assertEquals(1, link.offers.get(), "delay in ms: " + delay);
      } finally {
        a.engine.driver.close();
        b.engine.driver.close();
        clock.shutdown();
      }
    }
  }

  @Test
  void leaveTheSuffixForTheLearner(@TempDir Path data) throws InterruptedException {
    var clock = new Timeline();
    var link = new Link(action -> clock.schedule(clock.now() + 350, action));
    var group = Raft.group("fees").transport(link);
    var source = group.localPeer("a").directory(data.resolve("a")).bootstrap("a");
    var a = Engine.open(source, link.book(), clock, 42, Optional.empty());
    var b =
        Engine.open(group.localPeer("b").joinAsLearner(), link.book(), clock, 42, Optional.empty());
    try (var pool = new SnapshotPool(1, 16 << 20, 4 << 20, 4096, Optional.empty());
        a;
        b) {
      var leader = a.awaitLeadership(WAIT);
      var small = new SnapshotPool.Rate(4096, 4096);
      assertThrows(IllegalArgumentException.class, () -> a.paceSnapshotTransfers(small));
      var rate = new SnapshotPool.Rate(4096, 68L << 20);
      a.paceSnapshotTransfers(rate);
      assertThrows(IllegalArgumentException.class, () -> a.paceSnapshotTransfers(rate));

      var cut = leader.submitWithPosition(7L).position();
      a.saveSnapshot();
      var fee = leader.submitWithPosition(2L).position();

      // The caller stops waiting before B sees the packet. A still owns the install.
      assertThrows(
          OutcomeUnknownException.class, () -> leader.addVoter("b", Duration.ofMillis(150)));
      assertEquals(1, link.offers.get());
      var policy =
          new SnapshotPolicy(OptionalLong.of(1), OptionalLong.empty(), Optional.empty(), 1);
      var limits = new SnapshotPool.Grace(Duration.ofMillis(800), 4096);
      var request =
          new SnapshotPool.Request(
              policy,
              SnapshotPolicy.Check.ROUTINE,
              IMAGE_BYTES,
              2L * IMAGE_BYTES,
              4096,
              4096,
              0,
              OptionalLong.of(8 << 20),
              Optional.of(limits));
      long started = clock.now();
      a.scheduleSnapshots(pool, request, Duration.ofSeconds(2));
      clock.runUntil(started + 1, () -> false);
      var schedule = a.snapshotSchedule();
      var deferred = assertInstanceOf(SnapshotPool.Skipped.class, schedule.last().orElseThrow());
      assertEquals(SnapshotPool.Reason.REPLAY, deferred.reason());
      assertEquals(started + 800, schedule.nextMillis().orElseThrow());
      var flight = a.snapshotTransfers();
      assertEquals(1, flight.encoded());
      assertEquals(1, flight.outstanding());
      assertEquals(0, flight.replies());
      assertEquals(cut.index(), a.status().snapshotIndex());

      // B learns the fee from the suffix. Its reply releases A's writer
      // before the original alarm. A never has to send the new image.
      clock.runUntil(started + 799, () -> a.status().snapshotIndex() >= fee.index());
      assertTrue(a.status().snapshotIndex() >= fee.index());
      a.stopSnapshots();
      assertEquals(9L, b.readAtLeast(fee, WAIT));
      assertEquals(1, flight.outstanding());
      assertEquals(0, a.snapshotTransfers().outstanding());
      assertEquals(1, a.snapshotTransfers().replies());
      assertEquals(1, b.installations().activated());
      assertEquals(cut.index(), b.status().snapshotIndex());
      assertEquals(1, link.offers.get());
    } finally {
      // A closes its file driver. B leaves the simulated disk open for
      // a restart. The shared clock outlives both voters.
      b.engine.driver.close();
      clock.shutdown();
    }
  }

  @Test
  void shareOneSlotAcrossTwoDistricts() throws InterruptedException {
    shareOneSlot(300);
    shareOneSlot(9000);
  }

  private static void shareOneSlot(int timeout) throws InterruptedException {
    var clock = new Timeline();
    var delayed = new Link(Runnable::run, action -> clock.schedule(clock.now() + 700, action));
    var prompt = new Link(Runnable::run);
    var first = Raft.group("north").snapshotTimeout(Duration.ofMillis(timeout)).transport(delayed);
    var second = Raft.group("south").transport(prompt);
    var a =
        Engine.open(
            first.localPeer("a").bootstrap("a"), delayed.book(), clock, 42, Optional.empty());
    var b =
        Engine.open(
            first.localPeer("b").joinAsLearner(), delayed.book(), clock, 42, Optional.empty());
    var south =
        Engine.open(
            second.localPeer("a").bootstrap("a"), prompt.book(), clock, 42, Optional.empty());
    var ferry =
        Engine.open(
            second.localPeer("b").joinAsLearner(), prompt.book(), clock, 42, Optional.empty());
    var pool = new TransferPool(1, 476L << 20, 6, Duration.ofMillis(500));
    try (b;
        south;
        ferry;
        pool) {
      var other = south.awaitLeadership(WAIT);
      try (a) {
        assertTrue(pool.usage().isEmpty());
        a.shareSnapshotTransfers(pool);
        south.shareSnapshotTransfers(pool);
        assertThrows(IllegalArgumentException.class, () -> south.shareSnapshotTransfers(pool));
        assertEquals(new TransferPool.Usage(0, 0, 0, 0, 0), pool.usage().orElseThrow());

        var north = a.awaitLeadership(WAIT);
        assertEquals(7L, north.submit(7L));
        a.saveSnapshot();
        assertEquals(9L, other.submit(9L));
        south.saveSnapshot();

        // Close before or after the Raft exchange alarm. The transfer
        // still owns the slot until the transport finishes at 700 ms.
        assertThrows(
            OutcomeUnknownException.class, () -> north.addVoter("b", Duration.ofMillis(400)));
        assertEquals(timeout == 300 ? 1 : 0, a.snapshotTransfers().noReply());
        assertEquals(timeout == 300 ? 0 : 1, a.snapshotTransfers().outstanding());
        assertEquals(1, delayed.offers.get());
      }

      assertThrows(
          OutcomeUnknownException.class, () -> other.addVoter("b", Duration.ofMillis(150)));
      assertEquals(0, south.snapshotTransfers().encoded());
      assertEquals(0, prompt.offers.get());

      // Both districts have five-byte names. A 66-byte image header
      // and checksum and 28 route bytes accompany each 1 MiB state.
      long cost = 7 * (IMAGE_BYTES + 94L) - 28;
      var busy = CompletableFuture.supplyAsync(pool::usage).join().orElseThrow();
      assertEquals(new TransferPool.Usage(1, cost, 1, cost, 1), busy);
      clock.runUntil(clock.now() + 1000, () -> false);
      assertEquals(new TransferPool.Usage(0, 0, 1, cost, 0), pool.usage().orElseThrow());
      assertEquals(1, prompt.offers.get());
      assertEquals(1, ferry.installations().activated());
      assertEquals(9L, ferry.readLocal());
    } finally {
      a.engine.driver.close();
      b.engine.driver.close();
      south.engine.driver.close();
      ferry.engine.driver.close();
      clock.shutdown();
    }
    assertTrue(pool.usage().isEmpty());
  }

  @Test
  void releaseTheTicketAfterAnOversizedReply() throws InterruptedException {
    var clock = new Timeline();
    var link = new Link(Runnable::run);
    link.firstAnswer = ignored -> new byte[68 * 1024 * 1024 + 1];
    var group = Raft.group("fees").transport(link);
    var a =
        Engine.open(group.localPeer("a").bootstrap("a"), link.book(), clock, 42, Optional.empty());
    var b =
        Engine.open(group.localPeer("b").joinAsLearner(), link.book(), clock, 42, Optional.empty());
    try (a;
        b) {
      try (var packets = new TransferPool(1, 476L << 20, 6, Duration.ofMillis(500))) {
        a.shareSnapshotTransfers(packets);
      }

      // A's nine-second install timer would run past the promotion deadline.
      // End this attempt now. B can answer the retry from its published cut.
      promote(a, b, link);
      assertEquals(2, link.offers.get());
      assertEquals(1, link.restores.get());
    } finally {
      a.engine.driver.close();
      b.engine.driver.close();
      clock.shutdown();
    }
  }

  @Test
  void retryACoveredCutAfterLosingTheReply() throws InterruptedException {
    for (int late : new int[] {299, 300, 301, 600}) {
      var clock = new Timeline();
      var link = new Link(Runnable::run, action -> clock.schedule(clock.now() + late, action));
      var group = Raft.group("fees").snapshotTimeout(Duration.ofMillis(300)).transport(link);
      var a =
          Engine.open(
              group.localPeer("a").bootstrap("a"), link.book(), clock, 42, Optional.empty());
      var b =
          Engine.open(
              group.localPeer("b").joinAsLearner(), link.book(), clock, 42, Optional.empty());
      try (a;
          b) {
        var added = promote(a, b, link);
        // At 300 ms the deadline wins. The first success can arrive after a second call
        // has already confirmed the same cut. Only one restore runs on this open.
        clock.runUntil(clock.now() + 650, () -> false);
        assertEquals(late < 300 ? 1 : 2, link.offers.get());
        assertEquals(1, link.restores.get());
        var count = b.installations();
        assertEquals(link.offers.get(), count.offers());
        assertEquals((IMAGE_BYTES + 65L) * count.offers(), count.imageBytes());
        var sent = a.snapshotTransfers();
        // Three counted names, the method byte and the term add 27 bytes.
        long packet = IMAGE_BYTES + 65L + 27;
        assertEquals(count.offers(), sent.encoded());
        assertEquals(packet * sent.encoded(), sent.requestBytes());
        assertEquals(packet, sent.peakRequestBytes());
        assertEquals(late < 300 ? 0 : 1, sent.retries());
        assertEquals(sent.retries() * packet, sent.retryBytes());
        assertEquals(sent.retries(), sent.noReply());
        assertEquals(1, sent.replies());
        assertEquals(0, sent.outstanding());
        assertEquals(count.latest(), sent.latest());
        assertTrue(!sent.saturated() && sent.paced() == 0);
        assertEquals(late < 300 ? 0 : 1, count.covered());
        assertEquals(
            late < 300 ? Installations.Outcome.READY : Installations.Outcome.COVERED,
            count.outcome());
        assertEquals(1, count.activated());
        assertEquals(9L, b.readAtLeast(added, WAIT));
      } finally {
        a.engine.driver.close();
        b.engine.driver.close();
        clock.shutdown();
      }
    }
  }

  @Test
  void refuseTheImageBeforePublishing() throws InterruptedException {
    var clock = new Timeline();
    var link = new Link(Runnable::run);
    var group = Raft.group("fees").transport(link);
    var checking = new AtomicReference<Diagnostics>();
    var owner = new AtomicReference<Replica<Long, Long, Long>>();
    var broken =
        SUMS.snapshotsWith(
            "large-sum/1",
            Codec.of(
                value -> new byte[0],
                bytes -> {
                  checking.set(owner.get().diagnostics());
                  throw new IllegalArgumentException("Wrong book");
                }));
    var a =
        Engine.open(group.localPeer("a").bootstrap("a"), link.book(), clock, 42, Optional.empty());
    var b = Engine.open(group.localPeer("b").joinAsLearner(), broken, clock, 42, Optional.empty());
    owner.set(b);
    try (a;
        b) {
      var leader = a.awaitLeadership(WAIT);
      var cut = leader.submitWithPosition(7L).position();
      a.saveSnapshot();
      // A admitted the promotion. A timeout alone cannot tell its caller what B saved.
      var unknown =
          assertThrows(OutcomeUnknownException.class, () -> leader.addVoter("b", PROMOTION));
      assertInstanceOf(RequestTimeoutException.class, unknown.getCause());

      var expected =
          new Diagnostics.Image(
              new Diagnostics.Position(cut.term(), cut.index()),
              /* install= */ true,
              Diagnostics.Step.CHECK);
      assertEquals(expected, checking.get().image().orElseThrow());
      var failed = b.diagnostics();
      var seen = b.installations();
      assertEquals(Installations.Outcome.CHECKING, seen.outcome());
      assertEquals(1, seen.offers());
      assertEquals(0, seen.validated());
      assertEquals(0, seen.published());
      assertEquals(0, seen.activated());
      assertTrue(seen.edit().cut().isEmpty());
      assertTrue(failed.stopped() && failed.needsDrain());
      assertTrue(failed.log().snapshot().isEmpty());
      assertTrue(failed.lastRestore().isEmpty());
      assertEquals(expected, failed.image().orElseThrow());
    } finally {
      a.engine.driver.close();
      b.engine.driver.close();
      clock.shutdown();
    }
  }

  @Test
  void reportFailedInstallBeforeClosingTheLearner(@TempDir Path data)
      throws InterruptedException, IOException {
    var link = new Link(Runnable::run);
    var group = Raft.group("fees").transport(link);
    var north = group.localPeer("a").directory(data.resolve("a"));
    var south = group.localPeer("b").directory(data.resolve("b"));
    try (var a = north.bootstrap("a").open(link.book());
        var b = south.joinAsLearner().open(link.book())) {
      var leader = a.awaitLeadership(WAIT);
      var cut = leader.submitWithPosition(7L).position();
      a.saveSnapshot();

      // B can decode the image. A directory at the final name prevents
      // publication before the writer can move the log base.
      Files.createDirectory(data.resolve("b/quorumkit/image"));
      assertThrows(OutcomeUnknownException.class, () -> leader.addVoter("b", PROMOTION));
      var failed = b.installations();
      assertEquals(Installations.Outcome.FAILED, failed.outcome());
      assertEquals(Installations.Publication.UNCHANGED, failed.edit().publication());
      assertEquals(Installations.Step.NONE, failed.edit().through());
      assertEquals(cut.index(), failed.edit().cut().orElseThrow().index());
      assertEquals(1, failed.validated());
      assertEquals(0, failed.published());
      assertEquals(0, failed.activated());
      assertTrue(b.diagnostics().stopped());
      assertEquals(Diagnostics.Step.FAILED, b.diagnostics().image().orElseThrow().step());
      assertTrue(b.lastUpdate().isEmpty());
    }
  }

  @Test
  void rejectAnInstallBudgetOutsideTheCatchUpWindow() {
    var group = Raft.group("fees");
    for (var timeout : new Duration[] {Duration.ZERO, Duration.ofSeconds(10)}) {
      assertThrows(
          IllegalArgumentException.class,
          () -> {
            var configured = group.snapshotTimeout(timeout);
            assertEquals(timeout.toMillis(), configured.installMillis);
          });
    }

    assertEquals(1, group.snapshotTimeout(Duration.ofMillis(1)).installMillis);
    assertEquals(9999, group.snapshotTimeout(Duration.ofMillis(9999)).installMillis);
  }

  @Test
  void rejectTheSenderPoolBeforeCreatingTheReceiver(@TempDir Path data)
      throws InterruptedException {
    var link = new Link(Runnable::run);
    var group = Raft.group("fees");
    try (var pool = new TransferPool(1, 476L << 20, 6, Duration.ofMillis(500));
        var a =
            group
                .localPeer("a")
                .directory(data.resolve("a"))
                .transport(link)
                .bootstrap("a")
                .open(link.book())) {
      a.shareSnapshotTransfers(pool);
      var path = data.resolve("b");
      var bad =
          group
              .snapshotInstalls(pool)
              .localPeer("b")
              .transport(link)
              .directory(path)
              .snapshotTimeout(WAIT)
              .requestTimeout(WAIT)
              .joinAsLearner();
      var error =
          assertThrows(
              CompletionException.class,
              () -> {
                try (var opened = bad.open(link.book())) {
                  throw new AssertionError(opened.localPeer());
                }
              });
      assertInstanceOf(IllegalArgumentException.class, error.getCause());
      assertTrue(Files.notExists(path));
      assertTrue(!link.routes.containsKey("b"));
    }
  }

  @Test
  void restartTheLearnerAfterASlowInstall(@TempDir Path data) throws InterruptedException {
    var link = new Link(CompletableFuture.delayedExecutor(350, TimeUnit.MILLISECONDS)::execute);
    var group = Raft.group("fees").transport(link);
    var north = group.localPeer("a").directory(data.resolve("a"));
    try (var incoming = new TransferPool(1, 476L << 20, 6, Duration.ofMillis(500));
        var a = north.bootstrap("a").open(link.book())) {
      var south = group.snapshotInstalls(incoming).localPeer("b").directory(data.resolve("b"));
      CommitPosition added;
      try (var b = south.joinAsLearner().open(link.book())) {
        assertThrows(IllegalArgumentException.class, () -> b.shareSnapshotTransfers(incoming));
        added = promote(a, b, link);
        assertEquals(1, link.offers.get());
      }

      try (var reopened = south.open(link.book())) {
        assertEquals(9L, reopened.readAtLeast(added, WAIT));
        assertEquals(2, link.restores.get());
        var local = reopened.installations();
        assertEquals(1, local.reopened());
        assertEquals(0, local.activated());
        assertEquals(0, local.offers());
        assertTrue(local.latest().isEmpty());
      }
    }
  }
}
