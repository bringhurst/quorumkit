package org.quorumkit.coordination;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.nio.file.Path;
import java.time.Duration;
import java.util.List;
import java.util.concurrent.atomic.AtomicBoolean;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.Timeout;
import org.junit.jupiter.api.io.TempDir;
import org.junit.jupiter.params.ParameterizedTest;
import org.junit.jupiter.params.provider.ValueSource;
import org.quorumkit.machine.Codec;
import org.quorumkit.raft.RequestTimeoutException;
import org.quorumkit.raft.Simulation;

@NullMarked
@Timeout(20)
class CoordinationTest {
  private static final Duration TTL = Duration.ofSeconds(5);
  private static final Simulation.Plan PLAN =
      Simulation.group("press").voters("a", "b", "c").seed(42);

  @Test
  void transactionsCompareBothCreationAndChange() throws InterruptedException {
    try (var cluster = PLAN.open(Tree.stateMachine())) {
      var service = Coordination.serve(cluster, TTL);

      try (var session = Coordination.connect(service);
          var other = Coordination.connect(service)) {
        var name = session.node("/name", Codec.utf8());
        var receipt = session.node("/receipt", Codec.utf8());
        assertTrue(name.create("Dave"));

        // A later attempt to reuse this receipt must leave the name alone.
        var first = name.read();
        assertTrue(
            session
                .transaction()
                .set(name, first.version(), "Steve")
                .create(receipt, "Steve")
                .commit());

        var before = name.read();
        assertEquals(first.version().creationRevision(), before.version().creationRevision());
        assertTrue(
            before.version().lastModifiedRevision() > first.version().lastModifiedRevision());
        assertFalse(session.transaction().checkVersion(name, first.version()).commit());

        assertFalse(
            session
                .transaction()
                .set(name, before.version(), "Sam")
                .create(receipt, "Sam")
                .commit());
        assertEquals(before, name.read());

        // Put Steve back at the same path. The original creation version has expired.
        assertTrue(name.delete(before.version()));
        assertTrue(name.create("Steve"));
        assertFalse(name.compareAndSet(before.version(), "Sam"));
        assertThrows(
            IllegalArgumentException.class, () -> other.transaction().create(receipt, "Sam"));
      }
    }
  }

  @Test
  void recoverLostSequentialCreateAfterElection() throws InterruptedException {
    try (var cluster = PLAN.open(Tree.stateMachine())) {
      var service = Coordination.serve(cluster, TTL);
      var drop = new AtomicBoolean();

      try (var session =
          Coordination.connect(
              (request, timeout) -> {
                var reply = service.exchange(request, timeout);
                if (drop.getAndSet(false)) {
                  throw new IllegalStateException("lost reply");
                }

                return reply;
              },
              cluster::nowMillis)) {
        var peers = session.node("/peers", Codec.utf8());
        assertTrue(peers.create(""));
        drop.set(true);
        assertThrows(
            IllegalStateException.class,
            () -> peers.createChild("p-", "Alice", Node.Mode.EPHEMERAL_SEQUENTIAL));
        assertEquals(Session.State.SUSPENDED, session.state());

        // The next leader must return the path that the first leader already assigned.
        var first = cluster.awaitLeader();
        first.saveSnapshot();
        cluster.crash(first);
        String path = session.resume().orElseThrow();
        assertEquals(List.of(path), peers.childPaths());
        assertEquals("Alice", session.node(path, Codec.utf8()).read().value());

        var recovered = cluster.restart(first.localPeer());
        assertTrue(recovered.status().snapshotIndex() > 0);
        assertEquals(1L, session.counter("/count").addAndGet(1));
        assertEquals(3L, session.counter("/count").addAndGet(2));
      }
    }
  }

  @ParameterizedTest(name = "sequential create, save first: {0}")
  @ValueSource(booleans = {true, false})
  void recoverTheAssignedNumber(boolean before, @TempDir Path path) throws InterruptedException {
    try (var disk = new SessionDisk(path, TTL);
        var alice = Coordination.connect(disk);
        var bob = Coordination.connect(disk.service)) {
      var queue = alice.node("/queue", Codec.utf8());
      var reader = bob.node("/queue", Codec.utf8());
      assertTrue(queue.create("jobs"));
      long early = before ? disk.cut() : 0;
      var reply =
          disk.lose(() -> queue.createChild("p-", "Steve", Node.Mode.PERSISTENT_SEQUENTIAL));
      assertEquals(Session.State.SUSPENDED, alice.state());
      assertEquals("/queue/p-00000000000000000004", reply.path());
      assertEquals(4, reply.revision());
      var posted = reader.watch();
      Watch.Observation<String> original;
      try (posted) {
        original = posted.next(TTL);
      }
      disk.reopen(before ? early : disk.cut());

      assertEquals(reply.path(), alice.resume().orElseThrow());
      disk.checkRetry(false);
      assertThrows(IllegalStateException.class, alice::resume);
      try (var watch = reader.watch()) {
        assertEquals(original, watch.next(TTL));
        assertEquals(List.of(reply.path()), original.childPaths());
        var next = queue.createChild("p-", "Shirley", Node.Mode.PERSISTENT_SEQUENTIAL);
        assertEquals("/queue/p-00000000000000000005", next.path());
        var changed = watch.next(TTL);
        assertEquals(5, changed.revision());
        assertEquals(List.of(reply.path(), next.path()), changed.childPaths());
      }
    }
  }

  @ParameterizedTest(name = "printer registration and expiry, save first: {0}")
  @ValueSource(booleans = {true, false})
  void recoverTheOwnerAndThenItsExpiry(boolean before, @TempDir Path path)
      throws InterruptedException {
    try (var disk = new SessionDisk(path, TTL);
        var alice = Coordination.connect(disk);
        var bob = Coordination.connect(disk.service)) {
      var root = alice.node("/", Codec.utf8());
      var printer = bob.node("/printer", Codec.utf8());
      long registration = before ? disk.cut() : 0;
      var reply = disk.lose(() -> root.createChild("printer", "north", Node.Mode.EPHEMERAL));
      assertEquals("/printer", reply.path());
      var original = printer.read();
      assertEquals(new Version("/printer", 3, 3), original.version());
      disk.reopen(before ? registration : disk.cut());
      assertEquals(reply.path(), alice.resume().orElseThrow());
      disk.checkRetry(false);
      assertEquals(original, printer.read());

      // Leave Alice suspended on another registration. Only Bob renews
      // between the two service sweeps on this term's clock.
      disk.lose(() -> root.createChild("spare", "south", Node.Mode.EPHEMERAL));
      disk.service.expireIdleSessions(0);
      bob.renew();
      long expiry = before ? disk.cut() : 0;
      disk.service.expireIdleSessions(TTL.toMillis());
      Watch.Observation<String> gone;
      try (var watch = bob.node("/", Codec.utf8()).watch()) {
        gone = watch.next(TTL);
        assertTrue(gone.childPaths().isEmpty());
      }
      disk.reopen(before ? expiry : disk.cut());
      assertThrows(IllegalStateException.class, alice::resume);
      disk.checkRetry(true);
      assertEquals(Session.State.EXPIRED, alice.state());
      assertThrows(
          IllegalStateException.class,
          () -> root.createChild("printer", "north", Node.Mode.EPHEMERAL));
      try (var watch = bob.node("/", Codec.utf8()).watch()) {
        assertEquals(gone, watch.next(TTL));
        assertTrue(printer.create("replacement"));
        assertEquals(List.of("/printer"), watch.next(TTL).childPaths());
        assertFalse(printer.compareAndSet(original.version(), "old owner"));
      }
    }
  }

  @ParameterizedTest(name = "version check, save first: {0}")
  @ValueSource(booleans = {true, false})
  void recoverTheComparisonReply(boolean before, @TempDir Path path) throws InterruptedException {
    try (var disk = new SessionDisk(path, TTL);
        var alice = Coordination.connect(disk);
        var bob = Coordination.connect(disk.service)) {
      var name = alice.node("/1042", Codec.utf8());
      var file = bob.node("/1042", Codec.utf8());
      assertTrue(name.create("Dave"));
      var first = file.read().version();
      long early = before ? disk.cut() : 0;
      var corrected = disk.lose(() -> name.compareAndSet(first, "Steve"));
      assertEquals(Tree.Result.OK, corrected.result());
      var current = file.read();
      assertEquals(new Version("/1042", 3, 4), current.version());
      disk.reopen(before ? early : disk.cut());
      // Repeating the version check would now fail. The server must
      // return the saved success and leave Steve at the same revision.
      assertEquals("/1042", alice.resume().orElseThrow());
      disk.checkRetry(false);
      assertEquals(current, file.read());
      long next = before ? disk.cut() : 0;
      var refused = disk.lose(() -> name.compareAndSet(first, "Dave"));
      assertEquals(Tree.Result.CONFLICT, refused.result());
      assertEquals(5, refused.revision());
      disk.reopen(before ? next : disk.cut());
      assertTrue(alice.resume().isEmpty());
      disk.checkRetry(false);
      try (var watch = file.watch()) {
        var seen = watch.next(TTL);
        assertEquals(5, seen.revision());
        assertEquals(current, seen.current().orElseThrow());
        assertEquals("Steve", current.value());
      }
    }
  }

  @Test
  void expiryRespectsRenewalAndAdvancesTheFence() throws InterruptedException {
    try (var cluster = PLAN.open(Tree.stateMachine())) {
      var service = Coordination.serve(cluster, TTL);

      try (var alice = Coordination.connect(service);
          var bob = Coordination.connect(service);
          var first = alice.fencedLock("/printer").acquire(TTL)) {
        // Only Bob renews between sweeps, so the second sweep can expire Alice's lock.
        service.expireIdleSessions(0);
        assertThrows(
            RequestTimeoutException.class,
            () -> bob.fencedLock("/printer").acquire(Duration.ofMillis(100)));
        bob.renew();
        service.expireIdleSessions(TTL.toMillis());

        var election = bob.election("/printer");
        try (var second = election.campaign("Bob", TTL)) {
          assertEquals("Bob", election.leader().orElseThrow().value());
          assertTrue(second.fencingToken() > first.fencingToken());
          assertThrows(IllegalStateException.class, first::isLive);
          assertEquals(Session.State.EXPIRED, alice.state());
          assertTrue(second.isLive());
        }
      }
    }
  }

  @Test
  void closingATicketCanBeTheFirstNoticeOfExpiry() throws InterruptedException {
    try (var cluster = PLAN.open(Tree.stateMachine())) {
      var service = Coordination.serve(cluster, TTL);

      try (var alice = Coordination.connect(service)) {
        try (var first = alice.fencedLock("/printer").acquire(TTL)) {
          service.expireIdleSessions(cluster.nowMillis());
          cluster.advanceTime(TTL);
          service.expireIdleSessions(cluster.nowMillis());

          try (var bob = Coordination.connect(service);
              var second = bob.fencedLock("/printer").acquire(TTL)) {
            assertTrue(second.fencingToken() > first.fencingToken());
          }

          assertEquals(Session.State.CONNECTED, alice.state());
        }

        assertEquals(Session.State.EXPIRED, alice.state());
      }
    }
  }

  @Test
  void retryAReleaseAfterResumingTheSession() throws InterruptedException {
    try (var cluster = PLAN.open(Tree.stateMachine())) {
      var service = Coordination.serve(cluster, TTL);
      var drop = new AtomicBoolean();
      Coordination.Endpoint endpoint =
          (request, timeout) -> {
            var reply = service.exchange(request, timeout);
            if (drop.getAndSet(false)) {
              throw new IllegalStateException("Lost renewal reply");
            }

            return reply;
          };

      try (var session = Coordination.connect(endpoint, cluster::nowMillis)) {
        var members = session.members("/workers", Codec.utf8());
        var ticket = members.register("Alice");
        drop.set(true);
        assertThrows(IllegalStateException.class, session::renew);
        assertThrows(IllegalStateException.class, ticket::close);

        session.resume();
        ticket.close();
        assertTrue(members.list().isEmpty());
      }
    }
  }

  @Test
  void aRejectedRegistrationLeavesOtherTicketsAlone() throws InterruptedException {
    try (var cluster = PLAN.open(Tree.stateMachine())) {
      var service = Coordination.serve(cluster, TTL);

      try (var session = Coordination.connect(service);
          var existing = session.members("/workers", Codec.utf8()).register("Alice")) {
        var missing = session.members("/missing/workers", Codec.utf8());
        assertThrows(IllegalStateException.class, () -> missing.register("Bob"));

        assertEquals(Session.State.CONNECTED, session.state());
        assertTrue(existing.isLive());
      }
    }
  }

  @Test
  void aDelayedCreateReplyCannotAdoptAnotherRegistration() throws InterruptedException {
    try (var cluster = PLAN.open(Tree.stateMachine())) {
      var service = Coordination.serve(cluster, TTL);

      try (var other = Coordination.connect(service)) {
        var workers = other.node("/workers", Codec.utf8());
        assertTrue(workers.create(""));

        // Replace the first ticket while its create reply is still in flight.
        var replaced = new AtomicBoolean();
        Coordination.Endpoint delayed =
            (request, timeout) -> {
              var reply = service.exchange(request, timeout);
              if (!replaced.get() && !workers.childPaths().isEmpty()) {
                replaced.set(true);
                var ticket = other.node(workers.childPaths().getFirst(), Codec.utf8());
                assertTrue(ticket.delete(ticket.read().version()));
                assertTrue(ticket.create("Bob"));
              }

              return reply;
            };

        try (var alice = Coordination.connect(delayed, cluster::nowMillis);
            var old = alice.members("/workers", Codec.utf8()).register("Alice")) {
          var current = other.node(old.path(), Codec.utf8()).read();
          assertTrue(current.version().creationRevision() > old.version().creationRevision());
          assertFalse(old.isLive());
        }

        assertEquals(
            "Bob", other.node(workers.childPaths().getFirst(), Codec.utf8()).read().value());
      }
    }
  }

  @Test
  void keepTheCreationReceiptAfterAnEdit() throws InterruptedException {
    try (var cluster = PLAN.open(Tree.stateMachine())) {
      var service = Coordination.serve(cluster, TTL);

      try (var session = Coordination.connect(service)) {
        var ticket = session.members("/workers", Codec.utf8()).register("Alice");
        var worker = session.node(ticket.path(), Codec.utf8());
        var original = worker.read().version();

        try (ticket) {
          assertEquals(original, ticket.version());
          assertTrue(worker.compareAndSet(original, "Alice"));
          assertFalse(ticket.isLive());
        }

        var current = worker.read().version();
        assertEquals(original, ticket.version());
        assertEquals(ticket.fencingToken(), current.creationRevision());
        assertTrue(current.lastModifiedRevision() > original.lastModifiedRevision());
      }
    }
  }

  @Test
  void anExpiredBudgetCannotWinAnEmptyQueue() throws InterruptedException {
    try (var cluster = PLAN.open(Tree.stateMachine())) {
      var service = Coordination.serve(cluster, TTL);

      try (var session = Coordination.connect(service)) {
        var lock = session.fencedLock("/printer");
        long start = cluster.nowMillis();
        assertThrows(RequestTimeoutException.class, () -> lock.acquire(Duration.ofMillis(1)));
        assertEquals(start + 1, cluster.nowMillis());

        try (var turn = lock.acquire(TTL)) {
          assertTrue(turn.isLive());
        }
      }
    }
  }

  @Test
  void aLostWithdrawalCannotStrandATicketOnAnActiveSession() throws InterruptedException {
    try (var cluster = PLAN.open(Tree.stateMachine())) {
      var service = Coordination.serve(cluster, TTL);
      var dropNext = new AtomicBoolean();
      Coordination.Endpoint endpoint =
          (request, timeout) -> {
            if (dropNext.getAndSet(false)) {
              throw new IllegalStateException("Lost withdrawal");
            }

            try {
              return service.exchange(request, timeout);
            } catch (RequestTimeoutException failure) {
              dropNext.set(true);
              throw failure;
            }
          };

      try (var alice = Coordination.connect(service);
          var first = alice.fencedLock("/printer").acquire(TTL);
          var bob = Coordination.connect(endpoint, cluster::nowMillis)) {
        var lock = bob.fencedLock("/printer");
        var failure =
            assertThrows(RequestTimeoutException.class, () -> lock.acquire(Duration.ofMillis(200)));
        assertEquals("Lost withdrawal", failure.getSuppressed()[0].getMessage());
        assertEquals(Session.State.CLOSED, bob.state());
        assertEquals(List.of(first.path()), alice.node("/printer", Codec.utf8()).childPaths());
      }
    }
  }

  @Test
  void aWatchCannotOutwaitItsDeadlineDuringAnElection() throws InterruptedException {
    try (var cluster = PLAN.open(Tree.stateMachine())) {
      var service = Coordination.serve(cluster, TTL);

      try (var session = Coordination.connect(service);
          var watch = session.node("/name", Codec.utf8()).watch()) {
        cluster.crash(cluster.awaitLeader());
        long start = cluster.nowMillis();
        assertThrows(RequestTimeoutException.class, () -> watch.next(Duration.ofMillis(5)));
        assertEquals(start + 5, cluster.nowMillis());
        assertTrue(watch.next(TTL).current().isEmpty());
      }
    }
  }

  @Test
  void aWatchSpendsOneBudgetOnItsReadAndWait() throws InterruptedException {
    try (var cluster = PLAN.open(Tree.stateMachine())) {
      var service = Coordination.serve(cluster, TTL);

      try (var session = Coordination.connect(service);
          var watch = session.node("/name", Codec.utf8()).watch()) {
        watch.next(TTL);
        long start = cluster.nowMillis();
        assertThrows(RequestTimeoutException.class, () -> watch.next(Duration.ofMillis(100)));
        assertEquals(start + 100, cluster.nowMillis());
      }
    }
  }

  @Test
  void watchTracksRegistrationAndRemoval() throws InterruptedException {
    try (var cluster = PLAN.open(Tree.stateMachine())) {
      var service = Coordination.serve(cluster, TTL);

      try (var session = Coordination.connect(service);
          var changes = session.node("/printers", Codec.utf8()).watch()) {
        var initial = changes.next(TTL);
        assertTrue(initial.current().isEmpty());

        try (var registration = session.members("/printers", Codec.utf8()).register("press-7")) {
          var live = changes.next(TTL);
          assertTrue(live.revision() > initial.revision());
          assertEquals(List.of(registration.path()), live.childPaths());
        }

        assertTrue(changes.next(TTL).childPaths().isEmpty());
      }
    }
  }
}
