package org.quorumkit.raft;

import java.io.IOException;
import java.io.UncheckedIOException;
import java.util.HashMap;
import java.util.Map;
import java.util.Set;
import org.jspecify.annotations.NullMarked;

/// What if A can reach only peers it suspects? Give each packet on a suspect link five extra
/// milliseconds. Send it when the timer fires even if another probe has just failed.
@NullMarked
public final class ScriptedProbes {
  public enum Feed {
    OFF,
    ACCURATE,
    STALE,
    CONTRADICTORY,
    WRONG
  }

  @FunctionalInterface
  public interface Delivery {
    void receive() throws IOException;
  }

  private record Link(int from, int to) {}

  private record Hint(long seen, boolean suspect) {}

  private static final long FRESH = 100;
  private final Timeline clock = new Timeline();
  private final Map<Link, Hint> hints = new HashMap<>();
  private Set<Integer> left = Set.of();

  public void advance(long millis) {
    clock.runUntil(clock.now() + millis, () -> false);
  }

  private static boolean cut(Link link, Set<Integer> side) {
    return side.contains(link.from()) != side.contains(link.to());
  }

  // Change only the data links. A probe may take a different route.
  public void partition(Set<Integer> side) {
    left = Set.copyOf(side);
  }

  public void split(int size, Set<Integer> side, Feed feed) {
    partition(side);
    report(size, side, feed);
  }

  // Sample the probe links now. Deliver each local result one millisecond later.
  public void report(int size, Set<Integer> side, Feed feed) {
    if (feed != Feed.OFF) {
      for (int from = 0; from < size; from++) {
        for (int to = 0; to < size; to++) {
          if (from != to) {
            var link = new Link(from, to);
            observe(link, cut(link, side), feed);
          }
        }
      }
    }

    advance(1);
  }

  private void observe(Link link, boolean missing, Feed feed) {
    long now = clock.now();
    var report =
        switch (feed) {
          case ACCURATE -> new Hint(now, missing);
          case STALE -> new Hint(now - FRESH, !missing);
          case CONTRADICTORY -> new Hint(now, link.from() % 2 != 0);
          case WRONG -> new Hint(now, !missing);
          case OFF -> throw new AssertionError(feed);
        };

    clock.schedule(now + 1, () -> hints.put(link, report));
  }

  public void heal(int size, Feed feed) {
    split(size, Set.of(), feed);
  }

  public void send(int from, int to, Delivery packet) {
    var link = new Link(from, to);
    var hint = hints.get(link);
    long now = clock.now();
    boolean wait = hint != null && hint.suspect() && now - hint.seen() < FRESH;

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
