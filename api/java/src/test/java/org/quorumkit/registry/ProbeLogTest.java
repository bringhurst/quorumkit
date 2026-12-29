package org.quorumkit.registry;

import static org.junit.jupiter.api.Assertions.assertEquals;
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
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.condition.EnabledIfSystemProperty;
import org.quorumkit.raft.ProbeClock;
import org.quorumkit.raft.SimulatedNetwork;
import org.quorumkit.registry.Placement.Report;
import org.quorumkit.registry.ProbeLinks.Link;
import org.quorumkit.swim.Report.Health;
import org.quorumkit.swim.Step.Outcome;
import org.quorumkit.swim.Swim;

/// A's alarm goes off a minute late. Has C been silent for a minute? Check the deadline on the
/// probe and the age of the reading separately.
@NullMarked
@EnabledIfSystemProperty(named = "quorumkit.swim", matches = "true")
final class ProbeLogTest {
  private static final Link AC = new Link(A, C);
  private static final Link BC = new Link(B, C);
  private static final Swim SETTINGS = new Swim(3, 10, 90_000, 3, 4);
  private static final Map<Long, String> HOSTS = Map.of(31L, "a", 12L, "b", 47L, "c");

  private final ProbeClock clock = new ProbeClock(new SimulatedNetwork());
  private final ProbeLog log = new ProbeLog(HOSTS);

  private ProbeNetwork open(Swim settings) {
    return new ProbeNetwork(clock, List.of(A, B, C), settings, log::observe);
  }

  private static Report reading(String observer, String host, long age, long silence) {
    return new Report(observer, host, Duration.ofMillis(age), Duration.ofMillis(silence));
  }

  @Test
  void bNeedsItsOwnMiss() {
    try (var probes = open(SETTINGS)) {
      assertTrue(log.snapshot(0).isEmpty());
      probes.cut(Set.of(AC, BC));
      probes.probe(A, C);
      clock.advance(10);

      probes.probe(A, B);
      clock.advance(2);
      assertEquals(Health.SUSPECT, probes.view(BC).report().state());
      var first = log.snapshot(clock.now());
      assertEquals(List.of(reading("a", "b", 0, 0), reading("a", "c", 2, 10)), first);

      probes.probe(B, C);
      clock.advance(10);
      assertEquals(
          List.of(reading("a", "b", 10, 0), reading("a", "c", 12, 10), reading("b", "c", 0, 10)),
          log.snapshot(clock.now()));
      assertEquals(2, first.size());
      assertThrows(UnsupportedOperationException.class, first::clear);
    }
  }

  @Test
  void aLateTimerCannotMakeARecentMiss() {
    try (var probes = open(SETTINGS)) {
      probes.cut(Set.of(AC));
      probes.probe(A, C);
      probes.pause(A, 60_010);
      clock.advance(60_010);
      assertEquals(List.of(reading("a", "c", 60_000, 10)), log.snapshot(clock.now()));

      probes.probe(A, C);
      clock.advance(10);
      assertEquals(List.of(reading("a", "c", 0, 10)), log.snapshot(clock.now()));

      clock.advance(9990);
      probes.probe(A, C);
      clock.advance(10);
      assertEquals(List.of(reading("a", "c", 0, 10_010)), log.snapshot(clock.now()));

      clock.advance(9991);
      probes.probe(A, C);
      clock.advance(10);
      assertEquals(List.of(reading("a", "c", 0, 10)), log.snapshot(clock.now()));
    }
  }

  @Test
  void aDeathNoticeDoesNotRefreshTheMiss() {
    try (var probes = open(new Swim(3, 10, 50, 3, 4))) {
      probes.cut(Set.of(AC));
      probes.probe(A, C);
      clock.advance(60);
      assertEquals(Health.DEAD, probes.view(AC).report().state());
      assertEquals(List.of(reading("a", "c", 50, 10)), log.snapshot(clock.now()));
    }
  }

  @Test
  void aRelayedAnswerEndsTheSilenceEvenWithoutGossip() {
    try (var probes = open(new Swim(3, 10, 90_000, 3, 0))) {
      probes.cut(Set.of(AC));
      probes.probe(A, C);
      clock.advance(10);

      probes.probe(A, C, B);
      clock.advance(10);
      assertEquals(Outcome.RELAYED, probes.results().getLast().outcome());
      assertEquals(Health.SUSPECT, probes.view(AC).report().state());
      assertEquals(List.of(reading("a", "c", 3, 0)), log.snapshot(clock.now()));

      probes.probe(A, C);
      clock.advance(10);
      assertEquals(List.of(reading("a", "c", 0, 10)), log.snapshot(clock.now()));
    }
  }

  @Test
  void aRefutationBeatsTheMissStillOnItsWay() {
    try (var probes = open(SETTINGS)) {
      probes.cut(Set.of(AC));
      probes.probe(A, C);
      clock.advance(10);

      // C's ACK gets lost. B carries C's new incarnation to A on a different ping.
      probes.cut(Set.of(new Link(C, A)));
      probes.probe(A, C);
      clock.advance(1);
      probes.probe(C, B);
      clock.advance(1);
      probes.probe(B, A);
      clock.advance(8);

      var miss = probes.results().getLast();
      assertEquals(Outcome.MISSED, miss.outcome());
      assertEquals(0, miss.incarnation());
      assertEquals(1, probes.view(AC).report().incarnation());
      assertEquals(reading("a", "c", 7, 0), log.snapshot(clock.now()).getFirst());
    }
  }

  @Test
  void onlyAHasHeardTheRefutation() {
    try (var probes = open(SETTINGS)) {
      probes.cut(Set.of(AC, BC));
      probes.probe(A, C);
      probes.probe(B, C);
      clock.advance(10);
      assertEquals(2, log.snapshot(clock.now()).size());

      probes.cut(Set.of(BC));
      probes.probe(A, C);
      probes.probe(B, C);
      clock.advance(10);
      assertEquals(1, probes.view(AC).report().incarnation());
      assertEquals(0, probes.view(BC).report().incarnation());
      assertEquals(List.of(reading("a", "c", 8, 0)), log.snapshot(clock.now()));

      // B's next miss is still for the old incarnation. A now probes the new one.
      probes.cut(Set.of(AC, BC));
      probes.probe(A, C);
      probes.probe(B, C);
      clock.advance(10);
      assertEquals(List.of(reading("a", "c", 0, 10)), log.snapshot(clock.now()));

      probes.cut(Set.of());
      probes.probe(B, C);
      clock.advance(2);
      assertEquals(
          List.of(reading("a", "c", 2, 10), reading("b", "c", 0, 0)), log.snapshot(clock.now()));
    }
  }

  @Test
  void theLauncherChoosesOneNodePerHost() {
    assertThrows(IllegalArgumentException.class, () -> new ProbeLog(Map.of(31L, "a", 12L, "a")));
    assertThrows(IllegalArgumentException.class, () -> new ProbeLog(Map.of(31L, " ")));

    var next = new HashMap<>(Map.of(31L, "a", 88L, "c"));
    var current = new ProbeLog(next);
    next.put(47L, "c");
    next.put(12L, "b");

    try (var probes = new ProbeNetwork(clock, List.of(A, B, C), SETTINGS, current::observe)) {
      probes.cut(Set.of(AC, new Link(B, A)));
      probes.probe(A, C);
      probes.probe(B, A);
      clock.advance(10);
      assertEquals(2, probes.results().size());
      assertTrue(current.snapshot(clock.now()).isEmpty());
    }
  }
}
