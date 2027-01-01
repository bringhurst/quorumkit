package org.quorumkit.registry;

import java.util.ArrayList;
import java.util.Arrays;
import java.util.Comparator;
import java.util.EnumMap;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.function.Consumer;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.raft.ProbeClock;
import org.quorumkit.registry.ProbeLinks.Desk;
import org.quorumkit.registry.ProbeLinks.Hint;
import org.quorumkit.registry.ProbeLinks.Link;
import org.quorumkit.swim.Detector;
import org.quorumkit.swim.Report;
import org.quorumkit.swim.Report.Health;
import org.quorumkit.swim.Step;
import org.quorumkit.swim.Swim;

/// Can B answer for C when only the ping from A to C gets lost? Give each hop one millisecond. SWIM
/// §3.1 gives A a direct wait and a deadline. Expect B's answer at 7 ms. The sign and the tills
/// share this clock and have separate links.
@NullMarked
final class ProbeNetwork implements AutoCloseable {
  private static final Swim SETTINGS = new Swim(3, 10, 50, 3, 4);
  private static final int PER_TICK = 4;
  private static final int CAPACITY = 16;

  private final ProbeClock clock;
  private final Consumer<Hint> observe;
  private final Consumer<Step> record;
  private final Map<Desk, Port> ports = new EnumMap<>(Desk.class);
  private final Map<Long, Desk> routes = new HashMap<>();
  private final Map<Link, Step.View> rows = new HashMap<>();
  private final List<Step.Result> results = new ArrayList<>();
  private Set<Link> cuts = Set.of();
  private int queued;
  private int peak;
  private long packets;
  private long bytes;
  private long lateness;
  private int full;
  private int throttled;
  private boolean closed;

  ProbeNetwork(ProbeClock clock, List<Desk> desks, Consumer<Hint> observe) {
    this(clock, desks, observe, SETTINGS, step -> {});
  }

  ProbeNetwork(ProbeClock clock, List<Desk> desks, Swim settings, Consumer<Step> record) {
    this(clock, desks, hint -> {}, settings, record);
  }

  private ProbeNetwork(
      ProbeClock clock,
      List<Desk> desks,
      Consumer<Hint> observe,
      Swim settings,
      Consumer<Step> record) {
    this.clock = clock;
    this.observe = observe;
    this.record = record;

    for (var desk : desks) {
      if (routes.put(node(desk), desk) != null) {
        throw new IllegalArgumentException("Duplicate desk");
      }
    }

    try {
      for (var desk : desks) {
        var others =
            desks.stream()
                .filter(other -> other != desk)
                .map(other -> new Report(node(other), 0, Health.ALIVE))
                .toList();

        var port = new Port(desk, others, settings);
        ports.put(desk, port);
        port.take(port.peer.lastStep());
      }
    } catch (RuntimeException | Error failure) {
      close();
      throw failure;
    }
  }

  // This test runs in one trusted JVM. Each sender has a private port. The launcher assigns node
  // IDs independently of voter numbers and never reuses a node in a run.
  private static long node(Desk desk) {
    return switch (desk) {
      case A -> 31;
      case B -> 12;
      case C -> 47;
      case D -> 94;
      case E -> 39;
    };
  }

  private Desk route(long id) {
    var desk = routes.get(id);
    if (desk == null) {
      throw new IllegalArgumentException("Unregistered node " + id);
    }

    return desk;
  }

  private Port port(Desk desk) {
    var port = ports.get(desk);
    if (port == null) {
      throw new IllegalArgumentException("No port for " + desk);
    }

    return port;
  }

  void cut(Set<Link> links) {
    cuts = Set.copyOf(links);
  }

  void probe(Desk from, Desk to, Desk... helpers) {
    var sender = port(from);
    if (clock.now() < sender.wake) {
      throw new IllegalStateException("Observer asleep");
    }

    var ids = Arrays.stream(helpers).mapToLong(ProbeNetwork::node).toArray();
    sender.take(sender.peer.probe(clock.now(), node(to), ids));
  }

  void pause(Desk desk, long millis) {
    var observer = port(desk);
    if (millis <= 0 || clock.now() < observer.wake) {
      throw new IllegalArgumentException("Choose a fresh pause");
    }

    observer.wake = Math.addExact(clock.now(), millis);
    observer.arm(observer.peer.lastStep());
  }

  Map<Link, Step.View> rows() {
    return Map.copyOf(rows);
  }

  Step.View view(Link link) {
    var row = rows.get(link);
    if (row == null) {
      throw new IllegalArgumentException("No observation for " + link);
    }

    return row;
  }

  List<Step.Result> results() {
    return List.copyOf(results);
  }

  // Count each accepted send once, even when a link drops it. A delayed
  // delivery keeps its queue slot. Waking a timer spends no packet credit.
  record Traffic(int queued, int peak, long packets, long bytes, long maxTimerLatenessMillis) {}

  Traffic traffic() {
    return new Traffic(queued, peak, packets, bytes, lateness);
  }

  int full() {
    return full;
  }

  int throttled() {
    return throttled;
  }

  private final class Port {
    final Desk desk;
    final Detector peer;
    Runnable cancel = () -> {};
    long wake;
    long tick;
    int sent;

    Port(Desk desk, List<Report> others, Swim settings) {
      this.desk = desk;

      // ProbeNetwork closes every port, including the ones opened before a later failure.
      @SuppressWarnings("MustBeClosedChecker")
      var detector = settings.open(node(desk), 1, clock.now(), others);
      peer = detector;
    }

    void take(Step step) {
      step.result().ifPresent(results::add);

      for (var view : step.changes()) {
        if (route(view.observer()) != desk) {
          throw new AssertionError("Wrong observer");
        }

        var link = new Link(desk, route(view.report().subject()));
        rows.put(link, view);
        observe.accept(new Hint(link, view.observedAt(), view.report().state() != Health.ALIVE));
      }

      record.accept(step);
      step.outgoing().forEach(this::send);
      arm(step);
    }

    void arm(Step step) {
      cancel.run();
      if (step.timers().isEmpty()) {
        return;
      }

      // Drain overdue timers before the next packet. At most one probe and four alarms can be
      // due here. Each timeout replaces the whole schedule.
      var next =
          step.timers().stream().min(Comparator.comparingLong(Step.Timer::due)).orElseThrow();
      long at = Math.max(wake, next.due());
      if (at <= clock.now()) {
        fire(next);
        return;
      }

      cancel = clock.schedule(at, () -> fire(next));
    }

    private void fire(Step.Timer timer) {
      long now = clock.now();
      lateness = Math.max(lateness, now - timer.due());
      take(peer.timeout(now, timer));
    }

    void send(Step.Packet packet) {
      if (tick != clock.now()) {
        tick = clock.now();
        sent = 0;
      }

      if (sent == PER_TICK) {
        throttled++;
        return;
      }

      if (queued == CAPACITY) {
        full++;
        return;
      }

      byte[] data = packet.bytes();
      sent++;
      packets++;
      bytes += data.length;
      var link = new Link(desk, route(packet.to()));
      if (!cuts.contains(link)) {
        queued++;
        peak = Math.max(peak, queued);
        clock.schedule(tick + 1, () -> deliver(link, data));
      }
    }
  }

  private void deliver(Link link, byte[] data) {
    if (closed || cuts.contains(link)) {
      queued--;
      return;
    }

    var receiver = port(link.to());
    if (clock.now() < receiver.wake) {
      clock.schedule(receiver.wake, () -> deliver(link, data));
      return;
    }

    queued--;
    receiver.take(receiver.peer.receive(clock.now(), node(link.from()), data));
  }

  @Override
  public void close() {
    closed = true;
    for (var port : ports.values()) {
      port.cancel.run();
      port.peer.close();
    }

    ports.clear();
  }
}
