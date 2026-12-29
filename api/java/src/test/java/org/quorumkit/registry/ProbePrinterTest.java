package org.quorumkit.registry;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertNotEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;
import static org.quorumkit.registry.ProbeLinks.Desk.A;
import static org.quorumkit.registry.ProbeLinks.Desk.B;
import static org.quorumkit.registry.ProbeLinks.Desk.C;

import java.time.Duration;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.concurrent.atomic.AtomicBoolean;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.Timeout;
import org.junit.jupiter.api.condition.EnabledIfSystemProperty;
import org.junit.jupiter.params.ParameterizedTest;
import org.junit.jupiter.params.provider.EnumSource;
import org.quorumkit.coordination.Coordination;
import org.quorumkit.coordination.Node;
import org.quorumkit.coordination.Session;
import org.quorumkit.coordination.Tree;
import org.quorumkit.machine.Codec;
import org.quorumkit.raft.ProbeClock;
import org.quorumkit.raft.RequestTimeoutException;
import org.quorumkit.raft.SimulatedNetwork;
import org.quorumkit.raft.Simulation;
import org.quorumkit.registry.PrinterDirectory.Warning;
import org.quorumkit.registry.ProbeLinks.Feed;
import org.quorumkit.registry.ProbeLinks.Link;
import org.quorumkit.swim.Report;
import org.quorumkit.swim.Report.Health;
import org.quorumkit.swim.Step;
import org.quorumkit.swim.Swim;

/// A declares C dead. Can Bob take the printer? Keep Alice's session open through a Raft election.
/// Expect Bob to wait until the service commits expiry and the printer installs his fence.
@NullMarked
@Timeout(20)
final class ProbePrinterTest {
  private static final Duration IDLE = Duration.ofSeconds(5);
  private static final Simulation.Plan PLAN =
      Simulation.group("press").voters("p", "q", "r").seed(42);
  private static final String ADDRESS = "press.example:9100";
  private static final String PRINTERS = "/printers";
  private static final String LOCK = "/queue";

  @ParameterizedTest
  @EnumSource(Feed.class)
  void onlyTheWarningChanges(Feed feed) throws InterruptedException {
    try (var group = PLAN.open(Tree.stateMachine())) {
      var service = Coordination.serve(group, IDLE);
      try (var alice = Coordination.connect(service);
          var bob = Coordination.connect(service);
          var old = alice.members(PRINTERS, Codec.utf8()).register(ADDRESS);
          var lock = alice.fencedLock(LOCK).acquire(IDLE);
          var next = bob.members(PRINTERS, Codec.utf8()).register(ADDRESS)) {
        var printers = bob.members(PRINTERS, Codec.utf8());
        var display =
            new PrinterDirectory(printers, 31, Map.of(old.version(), 47L, next.version(), 88L));
        var miss = new Step.View(31, new Report(47, 7, Health.SUSPECT), 100);

        // A cannot reach the first printer. B still can.
        switch (feed) {
          case OFF -> {}
          case ACCURATE, STALE -> display.observe(miss);
          case CONTRADICTORY -> {
            display.observe(miss);
            display.observe(new Step.View(12, new Report(47, 7, Health.ALIVE), 101));
          }
          case WRONG -> display.observe(new Step.View(31, new Report(88, 0, Health.DEAD), 100));
        }

        long now = feed == Feed.STALE ? 10_101 : 10_100;
        var entries = display.list(() -> now);
        assertEquals(2, entries.size());
        assertEquals(old.version(), entries.getFirst().printer().version());
        assertEquals(next.version(), entries.getLast().printer().version());
        assertEquals(47, entries.getFirst().node().orElseThrow());
        assertEquals(88, entries.getLast().node().orElseThrow());
        assertEquals(feed == Feed.WRONG, entries.getLast().warning().isPresent());
        assertEquals(
            feed == Feed.ACCURATE || feed == Feed.CONTRADICTORY,
            entries.getFirst().warning().isPresent());

        if (feed == Feed.ACCURATE) {
          assertEquals(
              new Warning(miss, Duration.ofSeconds(10)),
              entries.getFirst().warning().orElseThrow());
          display.observe(new Step.View(31, new Report(47, 8, Health.ALIVE), now));
          assertTrue(display.list(() -> now).getFirst().warning().isEmpty());
        }

        assertThrows(
            RequestTimeoutException.class,
            () -> bob.fencedLock(LOCK).acquire(Duration.ofMillis(250)));
        assertTrue(lock.isLive());
        assertTrue(old.isLive());
        assertTrue(next.isLive());
      }
    }
  }

  @Test
  void replacingOrEditingATicketEndsTheAssignment() throws InterruptedException {
    try (var group = PLAN.open(Tree.stateMachine())) {
      var service = Coordination.serve(group, IDLE);
      try (var alice = Coordination.connect(service);
          var bob = Coordination.connect(service)) {
        var printers = bob.members(PRINTERS, Codec.utf8());
        var old = alice.members(PRINTERS, Codec.utf8()).register(ADDRESS);
        var path = bob.node(old.path(), Codec.utf8());
        var display = new PrinterDirectory(printers, 31, Map.of(old.version(), 47L));

        try (old) {
          display.observe(new Step.View(31, new Report(47, 0, Health.DEAD), 10));
          assertTrue(display.list(() -> 9).getFirst().warning().isEmpty());
          assertTrue(display.list(() -> 10).getFirst().warning().isPresent());

          var initial = path.read();
          assertTrue(path.compareAndSet(initial.version(), ADDRESS));
          var edited = display.list(() -> 11).getFirst();
          assertTrue(edited.node().isEmpty());
          assertTrue(edited.warning().isEmpty());
          assertFalse(old.isLive());

          assertTrue(path.delete(edited.printer().version()));
          assertTrue(display.list(() -> 12).isEmpty());
          assertTrue(path.create(ADDRESS));
          assertNotEquals(
              initial.version().creationRevision(), path.read().version().creationRevision());
        }

        var replacement = display.list(() -> 13).getFirst();
        assertEquals(ADDRESS, replacement.printer().value());
        assertTrue(replacement.node().isEmpty());
        assertTrue(replacement.warning().isEmpty());
      }
    }
  }

  @Test
  void aliceLeavesWhileTheListIsOnItsWay() throws InterruptedException {
    try (var group = PLAN.open(Tree.stateMachine())) {
      var service = Coordination.serve(group, IDLE);
      try (var alice = Coordination.connect(service);
          var old = alice.members(PRINTERS, Codec.utf8()).register(ADDRESS)) {
        var leave = new AtomicBoolean();
        Coordination.Endpoint delayed =
            (request, timeout) -> {
              var reply = service.exchange(request, timeout);
              if (leave.getAndSet(false)) {
                // The reply already names Alice's printer. Remove it before Bob reads the list.
                old.close();
              }

              return reply;
            };

        try (var bob = Coordination.connect(delayed, group::nowMillis);
            var next = bob.members(PRINTERS, Codec.utf8()).register(ADDRESS)) {
          var printers = bob.members(PRINTERS, Codec.utf8());
          var assignments = new HashMap<>(Map.of(old.version(), 47L, next.version(), 88L));
          var display = new PrinterDirectory(printers, 31, assignments);
          assignments.clear();

          long start = group.nowMillis();
          var miss = new Step.View(31, new Report(88, 0, Health.SUSPECT), start);
          display.observe(miss);
          leave.set(true);
          var entries = display.list(group::nowMillis);

          assertEquals(1, entries.size());
          var entry = entries.getFirst();
          assertEquals(next.version(), entry.printer().version());
          assertEquals(88, entry.node().orElseThrow());
          assertEquals(
              new Warning(miss, Duration.ofMillis(group.nowMillis() - start)),
              entry.warning().orElseThrow());
          assertFalse(old.isLive());
          assertTrue(next.isLive());
        }
      }
    }
  }

  @Test
  void warningAgeUsesTheDetectorsUnsignedClock() throws InterruptedException {
    try (var group = PLAN.open(Tree.stateMachine())) {
      var service = Coordination.serve(group, IDLE);
      try (var bob = Coordination.connect(service);
          var ticket = bob.members(PRINTERS, Codec.utf8()).register(ADDRESS)) {
        var printers = bob.members(PRINTERS, Codec.utf8());
        var display = new PrinterDirectory(printers, 31, Map.of(ticket.version(), 88L));
        display.observe(new Step.View(31, new Report(88, 0, Health.SUSPECT), 0));
        assertTrue(display.list(() -> Long.MIN_VALUE).getFirst().warning().isEmpty());

        var death = new Step.View(31, new Report(88, 0, Health.DEAD), Long.MAX_VALUE);
        display.observe(death);
        var entries = display.list(() -> Long.MIN_VALUE);
        assertEquals(
            new Warning(death, Duration.ofMillis(1)), entries.getFirst().warning().orElseThrow());

        display.observe(new Step.View(31, new Report(88, 1, Health.LEFT), -1L));
        assertTrue(display.list(() -> 0).getFirst().warning().isEmpty());
      }
    }
  }

  // Only the printer writes this path. Give it the token of each successful acquisition.
  private static boolean install(Node<Long> fence, long token) throws InterruptedException {
    var current = fence.read();
    if (token == current.value()) {
      return true;
    }

    return token > current.value() && fence.compareAndSet(current.version(), token);
  }

  @Test
  @EnabledIfSystemProperty(named = "quorumkit.swim", matches = "true")
  void thePrinterKeepsAlicesFenceUntilBobInstallsHis() throws InterruptedException {
    var clock = new ProbeClock(new SimulatedNetwork());
    try (var group = PLAN.openOn(clock.network(), Tree.stateMachine())) {
      var service = Coordination.serve(group, IDLE);
      try (var alice = Coordination.connect(service);
          var bob = Coordination.connect(service);
          var old = alice.members(PRINTERS, Codec.utf8()).register(ADDRESS);
          var first = alice.fencedLock(LOCK).acquire(IDLE);
          var next = bob.members(PRINTERS, Codec.utf8()).register(ADDRESS);
          var press = Coordination.connect(service)) {
        var printers = bob.members(PRINTERS, Codec.utf8());
        var display =
            new PrinterDirectory(printers, 31, Map.of(old.version(), 47L, next.version(), 88L));

        // Leave Alice's job in flight across a Raft election and a change of worker.
        var fence = press.node("/fence", Codec.int64());
        var page = press.node("/page", Codec.utf8());
        assertTrue(fence.create(first.fencingToken()));
        var installed = fence.read();
        assertEquals(first.fencingToken(), installed.value());
        var delayed =
            press.transaction().checkVersion(fence, installed.version()).create(page, "Steve");

        var settings = new Swim(3, 10, 50, 3, 2);
        try (var probes =
            new ProbeNetwork(
                clock,
                List.of(A, B, C),
                settings,
                step -> step.changes().forEach(display::observe))) {
          var link = new Link(A, C);
          probes.cut(Set.of(link));
          probes.probe(A, C);
          clock.advance(60);
          var death = probes.view(link);
          assertEquals(Health.DEAD, death.report().state());

          var entries = display.list(clock::now);
          assertEquals(2, entries.size());
          assertEquals(
              new Warning(death, Duration.ofMillis(clock.now() - death.observedAt())),
              entries.getFirst().warning().orElseThrow());
          assertTrue(entries.getLast().warning().isEmpty());
          assertTrue(old.isLive());
          assertTrue(first.isLive());
        }

        service.expireIdleSessions(clock.now());
        group.crash(group.awaitLeader());
        clock.advance(IDLE.toMillis());
        service.expireIdleSessions(clock.now());

        var election = bob.election(LOCK);
        assertEquals(first.version(), election.leader().orElseThrow().version());
        assertThrows(
            RequestTimeoutException.class,
            () -> bob.fencedLock(LOCK).acquire(Duration.ofMillis(250)));
        assertTrue(first.isLive());

        clock.advance(IDLE.toMillis() / 2);
        bob.renew();
        press.renew();
        clock.advance(IDLE.toMillis() / 2);
        service.expireIdleSessions(clock.now());
        assertTrue(election.leader().isEmpty());
        assertThrows(IllegalStateException.class, old::isLive);
        assertEquals(Session.State.EXPIRED, alice.state());

        var remaining = display.list(clock::now);
        assertEquals(1, remaining.size());
        assertEquals(next.version(), remaining.getFirst().printer().version());
        assertTrue(remaining.getFirst().warning().isEmpty());

        try (var second = bob.fencedLock(LOCK).acquire(IDLE)) {
          assertTrue(second.fencingToken() > installed.value());
          assertEquals(second.version(), election.leader().orElseThrow().version());

          assertTrue(install(fence, first.fencingToken()));
          assertEquals(installed, fence.read());

          assertTrue(install(fence, second.fencingToken()));
          assertFalse(install(fence, first.fencingToken()));
          assertFalse(delayed.commit());
          assertTrue(page.readIfPresent().isEmpty());

          var current = fence.read();
          assertEquals(second.fencingToken(), current.value());
          assertTrue(
              press
                  .transaction()
                  .checkVersion(fence, current.version())
                  .create(page, "Shirley")
                  .commit());
          assertEquals("Shirley", page.read().value());
        }
      }
    }
  }
}
