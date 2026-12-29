package org.quorumkit.transport;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertInstanceOf;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.io.IOException;
import java.nio.file.Path;
import java.time.Duration;
import java.util.List;
import java.util.OptionalLong;
import java.util.concurrent.ArrayBlockingQueue;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.ExecutionException;
import javax.net.ssl.SSLHandshakeException;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.Timeout;
import org.junit.jupiter.api.condition.EnabledIfSystemProperty;
import org.junit.jupiter.api.io.TempDir;
import org.quorumkit.swim.Detector;
import org.quorumkit.swim.Report;
import org.quorumkit.swim.Report.Health;
import org.quorumkit.swim.Step;
import org.quorumkit.swim.Step.Kind;
import org.quorumkit.swim.Step.Outcome;
import org.quorumkit.swim.Step.Result;
import org.quorumkit.swim.Step.Timer;
import org.quorumkit.swim.Step.View;
import org.quorumkit.swim.Swim;

/// D takes C's address. Whose ACK is waiting at A? Keep the name from the TLS connection with each
/// packet. C's last ACK must leave A's probe of D running. See SWIM §§3.1 and 4.2.
@NullMarked
@Timeout(30)
@EnabledIfSystemProperty(named = "quorumkit.transport", matches = "true")
class AddressTest {
  private static final Duration WAIT = Duration.ofSeconds(5);
  private static final String PROBES = "registry probes";
  private static final Swim SETTINGS = new Swim(3, 10, 50, 3, 2);

  private record Desks(TlsPeer a, TlsPeer c, TlsPeer d, PermitCount permits) {}

  private static TlsPeer node(TlsPeer desk, long id) {
    return new TlsPeer(Long.toUnsignedString(id), desk.keys(), desk.certificate(), desk.port());
  }

  private static Desks desks(Path home) throws IOException, InterruptedException {
    var keys = home.resolve("keys");
    try (var first = TlsPeer.reserve();
        var second = TlsPeer.reserve();
        var shared = TlsPeer.reserve();
        var moved = TlsPeer.reserve()) {
      var a = TlsPeer.create(keys, "a", "a", first.getLocalPort());
      var b = TlsPeer.create(keys, "b", "b", second.getLocalPort());
      var c = TlsPeer.create(keys, "c", "c", shared.getLocalPort());
      var d = TlsPeer.create(keys, "d", "d", shared.getLocalPort());
      assertEquals(c.port(), d.port());

      var permits = new PermitCount(home.resolve("stores"), a, b, c, d, moved.getLocalPort());
      return new Desks(node(a, 31), node(c, 47), node(d, 88), permits);
    }
  }

  // The TLS thread acknowledges one place in the queue. Only the test thread runs the detector.
  @FunctionalInterface
  private interface Delivery {
    Step deliver(Detector peer, long now);
  }

  private static final class Port implements Tls.Receiver {
    private final String name;
    private final Tls link;
    private final ArrayBlockingQueue<Delivery> queue = new ArrayBlockingQueue<>(1);

    Port(TlsPeer peer) {
      name = peer.name();
      link = new Tls(peer.keys(), WAIT);
    }

    Transport.Registration bind() {
      return link.bind(PROBES, name, this);
    }

    @Override
    public CompletableFuture<byte[]> receive(String sender, byte[] packet) {
      long node = Long.parseUnsignedLong(sender);
      if (!Long.toUnsignedString(node).equals(sender)
          || !queue.offer((peer, now) -> peer.receive(now, node, packet))) {
        return CompletableFuture.failedFuture(new IllegalArgumentException("Packet refused"));
      }

      return CompletableFuture.completedFuture(new byte[0]);
    }

    void send(Step step) throws InterruptedException, ExecutionException {
      assertEquals(1, step.outgoing().size());
      var packet = step.outgoing().getFirst();
      var call = link.send(PROBES, name, Long.toUnsignedString(packet.to()), packet.bytes());
      assertEquals(0, call.toCompletableFuture().get().length);
    }

    Step deliver(Detector peer, long now) {
      return queue.remove().deliver(peer, now);
    }
  }

  // C answers each suspicion on the next ACK. A gets a second copy of the suspicion later.
  private static void refute(Detector a, Port left, Detector c, Port right) throws Exception {
    for (int incarnation = 0; incarnation <= 7; incarnation++) {
      long now = 10L * incarnation;
      var suspicion = new Report(47, incarnation, Health.SUSPECT);
      var alarm = a.notice(now, suspicion).timers().getFirst();
      assertEquals(incarnation, alarm.incarnation());

      left.send(a.probe(now, 47));
      right.send(right.deliver(c, now + 1));

      var ack = left.deliver(a, now + 2);
      var alive = new Report(47, incarnation + 1, Health.ALIVE);
      assertEquals(List.of(new View(31, alive, now + 2)), ack.changes());
      assertEquals(Outcome.DIRECT, ack.result().orElseThrow().outcome());
      assertTrue(ack.timers().isEmpty());

      var delayed = a.notice(now + 3, suspicion);
      assertTrue(delayed.changes().isEmpty());
      assertTrue(delayed.timers().isEmpty());
    }
  }

  @SuppressWarnings("SystemOut") // The port reuse guide shows these events with Gradle's --info.
  private static void event(long now, long observer, String action) {
    IO.println(now + " ms: " + observer + " " + action);
  }

  private static void trace(Step step) {
    step.result()
        .ifPresent(
            r -> event(r.observedAt(), r.observer(), "probed " + r.subject() + ": " + r.outcome()));

    for (var view : step.changes()) {
      var report = view.report();
      var news = report.state() + " at incarnation " + report.incarnation();
      event(view.observedAt(), view.observer(), "sees " + report.subject() + " " + news);
    }
  }

  // Leave C's last reply in A's inbox past the deadline.
  private static Timer holdReply(Detector a, Port left, Detector c, Port right) throws Exception {
    var ping = a.probe(80, 47);
    left.send(ping);
    right.send(right.deliver(c, 81));

    var miss = a.timeout(90, ping.timers().getFirst());
    assertEquals(
        new Result(Outcome.MISSED, 31, 47, 1, 9, 8, 80, 90, 90, OptionalLong.empty()),
        miss.result().orElseThrow());
    assertEquals(List.of(new View(31, new Report(47, 8, Health.SUSPECT), 90)), miss.changes());
    assertEquals(List.of(new Timer(Kind.EXPIRE, 31, 47, 0, 0, 8, 140)), miss.timers());
    trace(miss);

    return miss.timers().getFirst();
  }

  @Test
  void onlyCMayReopenItsStore(@TempDir Path home) throws Exception {
    var permits = desks(home).permits();
    var receipts = permits.firstShift();

    permits.reopen(receipts);
  }

  @Test
  @EnabledIfSystemProperty(named = "quorumkit.swim", matches = "true")
  void anAckKeepsItsSenderAcrossAChangeOfAddress(@TempDir Path home) throws Exception {
    var keys = desks(home);
    var permits = keys.permits();
    var receipts = permits.firstShift();

    TlsPeer.enroll(keys.a(), keys.c());
    handoff(keys);

    permits.reopen(receipts);
  }

  private static void handoff(Desks keys) throws Exception {
    var left = new Port(keys.a());
    var old = new Port(keys.c());
    var next = new Port(keys.d());
    var counter = new Report(31, 0, Health.ALIVE);
    var press = new Report(47, 0, Health.ALIVE);
    var spare = new Report(88, 0, Health.ALIVE);

    try (var a = SETTINGS.open(31, 1, 0, List.of(press, spare))) {
      Timer alarm;
      var original = left.bind();
      try (original;
          var c = SETTINGS.open(47, 2, 0, List.of(counter, spare));
          var first = old.bind()) {
        refute(a, left, c, old);
        alarm = holdReply(a, left, c, old);
      }

      // Open A with C's pin and no cached connections. Only the next bind reads D's pin.
      try (var stale = left.bind()) {
        TlsPeer.enroll(keys.a(), keys.d());
        try (var second = next.bind()) {
          var retry = a.probe(90, 47);
          var refused = assertThrows(ExecutionException.class, () -> left.send(retry));
          assertInstanceOf(SSLHandshakeException.class, refused.getCause());
          assertTrue(next.queue.isEmpty());

          var missed = a.timeout(100, retry.timers().getFirst());
          assertEquals(Outcome.MISSED, missed.result().orElseThrow().outcome());
          assertEquals(List.of(alarm), missed.timers());
          trace(missed);
        }
      }

      try (var d = SETTINGS.open(88, 3, 100, List.of(counter, press));
          var replacement = next.bind();
          var updated = left.bind()) {
        original.close();

        probeSpare(a, left, d, next, alarm);
      }
    }
  }

  private static void probeSpare(Detector a, Port left, Detector d, Port next, Timer alarm)
      throws Exception {
    var ping = a.probe(100, 88);
    left.send(ping);

    var late = left.deliver(a, 101);
    assertTrue(late.result().isEmpty());
    assertTrue(late.changes().isEmpty());
    assertEquals(ping.timers(), late.timers());

    var answer = next.deliver(d, 101);
    assertEquals(List.of(new View(88, new Report(47, 8, Health.SUSPECT), 101)), answer.changes());
    assertEquals(List.of(new Timer(Kind.EXPIRE, 88, 47, 0, 0, 8, 151)), answer.timers());
    assertEquals(0, answer.incarnation());
    trace(answer);

    next.send(answer);

    var ack = left.deliver(a, 102);
    assertEquals(
        new Result(Outcome.DIRECT, 31, 88, 1, 11, 0, 100, 110, 102, OptionalLong.empty()),
        ack.result().orElseThrow());
    assertEquals(List.of(alarm), ack.timers());
    trace(ack);

    var death = a.timeout(140, alarm);
    assertEquals(List.of(new View(31, new Report(47, 8, Health.DEAD), 140)), death.changes());
    assertTrue(death.timers().isEmpty());
    trace(death);

    next.send(d.probe(140, 31));
    left.send(left.deliver(a, 141));
    var back = next.deliver(d, 142);
    assertEquals(List.of(new View(88, new Report(47, 8, Health.DEAD), 142)), back.changes());
    assertTrue(back.timers().isEmpty());
    assertEquals(
        new Result(Outcome.DIRECT, 88, 31, 3, 1, 0, 140, 150, 142, OptionalLong.empty()),
        back.result().orElseThrow());
    trace(back);
  }
}
