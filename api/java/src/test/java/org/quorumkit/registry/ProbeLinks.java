package org.quorumkit.registry;

import java.io.IOException;
import java.io.UncheckedIOException;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.Set;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.raft.ProbeClock;

/// What if A can reach only peers it suspects? Give each packet on a suspect link five extra
/// milliseconds. Send it when the timer fires even if another probe has just failed.
@NullMarked
final class ProbeLinks {
  // Desk names identify hosts. Each driver looks up its own peer numbers in the seating plan.
  enum Desk {
    A,
    B,
    C,
    D,
    E
  }

  enum Feed {
    OFF,
    ACCURATE,
    STALE,
    CONTRADICTORY,
    WRONG
  }

  @FunctionalInterface
  interface Delivery {
    void receive() throws IOException;
  }

  record Link(Desk from, Desk to) {}

  record Hint(Link link, long seen, boolean suspect) {}

  // A steady stream of bad reports gets one delay window. A good report or a quiet window
  // lets the next miss start a new one.
  private record Preference(Hint latest, long since) {
    boolean continues(Hint next) {
      return latest.suspect() && next.suspect() && next.seen() - latest.seen() < FRESH;
    }

    boolean delay(long now) {
      return latest.suspect() && now - since < FRESH;
    }
  }

  private static final long FRESH = 100;
  private final ProbeClock clock;
  private final Map<Link, Preference> hints = new HashMap<>();
  private Set<Desk> left = Set.of();

  ProbeLinks(ProbeClock clock) {
    this.clock = clock;
  }

  static boolean cut(Link link, Set<Desk> side) {
    return side.contains(link.from()) != side.contains(link.to());
  }

  // Change only the data links. A probe may take a different route.
  void partition(Set<Desk> side) {
    left = Set.copyOf(side);
  }

  // Sample the probe links now. Deliver each local result one millisecond later.
  void report(List<Desk> desks, Set<Desk> side, Feed feed) {
    if (feed != Feed.OFF) {
      for (int i = 0; i < desks.size(); i++) {
        var from = desks.get(i);
        for (var to : desks) {
          if (from != to) {
            var link = new Link(from, to);
            script(link, cut(link, side), feed, i);
          }
        }
      }
    }

    clock.advance(1);
  }

  private void script(Link link, boolean missing, Feed feed, int observer) {
    long now = clock.now();
    var report =
        switch (feed) {
          case ACCURATE -> new Hint(link, now, missing);
          case STALE -> new Hint(link, now - FRESH, !missing);
          case CONTRADICTORY -> new Hint(link, now, observer % 2 != 0);
          case WRONG -> new Hint(link, now, !missing);
          case OFF -> throw new AssertionError(feed);
        };

    clock.schedule(now + 1, () -> observe(report));
  }

  void observe(Hint report) {
    var last = hints.get(report.link());
    if (report.seen() > clock.now() || (last != null && report.seen() < last.latest().seen())) {
      return;
    }

    long since = last != null && last.continues(report) ? last.since() : report.seen();
    hints.put(report.link(), new Preference(report, since));
  }

  void send(Desk from, Desk to, Delivery packet) {
    var link = new Link(from, to);
    var hint = hints.get(link);
    long now = clock.now();
    boolean wait = hint != null && hint.delay(now);

    clock.schedule(
        now + (wait ? 5 : 0),
        () -> {
          if (!cut(link, left)) {
            clock.schedule(clock.now() + 1, () -> deliver(link, packet));
          }
        });
  }

  private void deliver(Link link, Delivery packet) {
    if (cut(link, left)) {
      return;
    }

    try {
      packet.receive();
    } catch (IOException failure) {
      throw new UncheckedIOException(failure);
    }
  }
}
