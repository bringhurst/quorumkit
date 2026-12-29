package org.quorumkit.coordination;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.time.Duration;
import java.util.List;
import java.util.concurrent.atomic.AtomicBoolean;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.Timeout;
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
