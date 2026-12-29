package org.quorumkit.registry;

import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertSame;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import io.opentelemetry.api.common.AttributeKey;
import io.opentelemetry.api.common.Attributes;
import io.opentelemetry.api.trace.Span;
import io.opentelemetry.api.trace.StatusCode;
import io.opentelemetry.sdk.testing.junit5.OpenTelemetryExtension;
import java.io.IOException;
import java.time.Duration;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.Optional;
import java.util.Set;
import java.util.concurrent.ArrayBlockingQueue;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.Executors;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicInteger;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.Timeout;
import org.junit.jupiter.api.extension.RegisterExtension;
import org.quorumkit.coordination.Coordination;
import org.quorumkit.coordination.Tree;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.paxos.Journal;
import org.quorumkit.paxos.Paxos;
import org.quorumkit.paxos.Status.Phase;
import org.quorumkit.paxos.Step;
import org.quorumkit.raft.OutcomeUnknownException;
import org.quorumkit.raft.Simulation;
import org.quorumkit.raft.Status;
import org.quorumkit.registry.RegistryTelemetry.Peer;

@NullMarked
@Timeout(20)
class RegistryTelemetryTest {
  @RegisterExtension
  static final OpenTelemetryExtension telemetry = OpenTelemetryExtension.create();

  private static final StateMachine<Long, Long, Long> ORDERS =
      StateMachine.returningNewState(0L, Codec.int64(), Long::sum).snapshotsWith(Codec.int64());

  private final RegistryTelemetry recorder = new RegistryTelemetry(telemetry.getOpenTelemetry());

  @Test
  void oneRegistrationFollowsTheElectionAndStopsWithTheReplica() throws InterruptedException {
    var labels = Attributes.of(AttributeKey.stringKey("Peer"), "counter");
    try (var cluster = Simulation.group("orders").voters("a").open(ORDERS)) {
      var peer = cluster.peer("a");
      try (var registration = recorder.observe(Peer.COUNTER, peer::status)) {
        assertEquals(
            0L, gauges(labels).getOrDefault("ExampleApplication.QuorumKit.RaftIsLeader", -1L));
        assertEquals(0L, cluster.nowMillis());

        cluster.awaitLeader();
        assertEquals(3L, recorder.trace("registry.charge", () -> peer.submit(3L)));
        peer.saveSnapshot();

        var status = peer.status();
        assertTrue(status.snapshotIndex() > 0);
        assertEquals(
            Map.of(
                "ExampleApplication.QuorumKit.RaftIsLeader",
                1L,
                "ExampleApplication.QuorumKit.RaftTerm",
                status.term(),
                "ExampleApplication.QuorumKit.RaftApplyLag",
                0L,
                "ExampleApplication.QuorumKit.RaftSnapshotIndex",
                status.snapshotIndex()),
            gauges(labels));
      }

      assertTrue(gauges(labels).isEmpty());
      try (var registration = recorder.observe(Peer.COUNTER, peer::status)) {
        cluster.crash(peer);
        assertTrue(gauges(labels).isEmpty());
      }
    }
  }

  private static Map<String, Long> gauges(Attributes labels) {
    var values = new HashMap<String, Long>();
    for (var metric : telemetry.getMetrics()) {
      for (var point : metric.getLongGaugeData().getPoints()) {
        assertEquals(labels, point.getAttributes());
        values.put(metric.getName(), point.getValue());
      }
    }
    return values;
  }

  @Test
  void addingAPeerAddsAPointToEachGauge() {
    var peer = AttributeKey.stringKey("Peer");
    var labels = Set.of(Attributes.of(peer, "counter"), Attributes.of(peer, "printer"));

    try (var cluster = Simulation.group("orders").voters("a", "b").open(ORDERS);
        var counter = recorder.observe(Peer.COUNTER, cluster.peer("a")::status);
        var printer = recorder.observe(Peer.PRINTER, cluster.peer("b")::status)) {
      var metrics = telemetry.getMetrics();
      assertEquals(4, metrics.size());

      for (var metric : metrics) {
        var points = metric.getLongGaugeData().getPoints();
        assertEquals(2, points.size());
        assertEquals(
            labels, Set.copyOf(points.stream().map(point -> point.getAttributes()).toList()));
      }
    }
  }

  @Test
  void twoGroupsCanBothCallTheirVoterA() throws IOException {
    try (var orders = Simulation.group("orders").voters("a").open(ORDERS);
        var gifts = Simulation.group("gifts").voters("a").open(ORDERS);
        var printer = recorder.observe(Peer.PRINTER, gifts.peer("a")::status)) {
      var first = orders.awaitLeader();
      try (var counter = recorder.observe(Peer.COUNTER, first::status)) {
        MetricReader.check(telemetry.getMetrics(), "/groups.txt");
      }

      orders.crash(first);
      gifts.awaitLeader();
      MetricReader.check(telemetry.getMetrics(), "/printer.txt");

      var back = orders.restart("a");
      try (var counter = recorder.observe(Peer.COUNTER, back::status)) {
        orders.awaitLeader();
        MetricReader.check(telemetry.getMetrics(), "/reopened.txt");
      }
    }

    assertTrue(telemetry.getMetrics().isEmpty());
  }

  @Test
  void subtractBeforeFittingTheAnswerOnTheChart() throws IOException {
    // The log ends at 2^64 - 1. The owner has applied through 2^64 - 4.
    var status =
        new Status(
            Status.Role.LEADER,
            -1L,
            Optional.of("a"),
            -1L,
            -1L,
            -4L,
            -5L,
            0,
            /* leaderReady= */ true,
            /* changingVoters= */ false,
            /* transferring= */ false,
            List.of("a"),
            List.of());
    var copies = new AtomicInteger();

    try (var registration =
        recorder.observe(
            Peer.COUNTER,
            () -> {
              copies.incrementAndGet();
              return status;
            })) {
      MetricReader.check(telemetry.getMetrics(), "/raft.txt");
      assertEquals(1, copies.get());
    }

    assertEquals(3, RegistryTelemetry.applyLag(Long.MIN_VALUE, Long.MAX_VALUE - 2));
    assertEquals(Long.MAX_VALUE, RegistryTelemetry.applyLag(-1L, 1));
    assertEquals(0, RegistryTelemetry.applyLag(1, -1L));
  }

  @Test
  void closingOneChartLeavesBothGroupsRunning() throws Exception {
    var captured = new CompletableFuture<Status>();
    var resume = new CompletableFuture<Boolean>();

    try (var orders = Simulation.group("orders").voters("a").open(ORDERS);
        var gifts = Simulation.group("gifts").voters("a").open(ORDERS);
        var readers = Executors.newVirtualThreadPerTaskExecutor()) {
      var a = orders.peer("a");
      var b = gifts.peer("a");
      var counter =
          recorder.observe(
              Peer.COUNTER,
              () -> {
                var view = a.status();
                captured.complete(view);
                resume.join();
                return view;
              });

      try (counter;
          var printer = recorder.observe(Peer.PRINTER, b::status)) {
        assertThrows(IllegalStateException.class, () -> recorder.observe(Peer.COUNTER, b::status));
        var collection = readers.submit(telemetry::getMetrics);
        try {
          assertEquals(Status.Role.FOLLOWER, captured.get(5, TimeUnit.SECONDS).role());
          assertEquals(3, orders.awaitLeader().submit(3L));
          assertEquals(4, gifts.awaitLeader().submit(4L));
          readers.submit(counter::close).get(5, TimeUnit.SECONDS);
        } finally {
          resume.complete(true);
        }

        // The paused reader gets one last view. Later collections see only the printer.
        var first = collection.get();
        assertEquals(4, first.size());
        for (var metric : first) {
          var points = metric.getLongGaugeData().getPoints();
          assertEquals(2, points.size());
          for (var point : points) {
            if (point.getAttributes().equals(Peer.COUNTER.labels())) {
              assertEquals(0, point.getValue());
            }
          }
        }

        assertEquals(4, gauges(Peer.PRINTER.labels()).size());
        assertEquals(5, a.submit(2L));
        assertEquals(7, b.submit(3L));
      }

      try (var replacement = recorder.observe(Peer.COUNTER, b::status)) {
        counter.close();
        assertEquals(4, gauges(Peer.COUNTER.labels()).size());
      }
    }
  }

  private static byte[] to(int peer, Step<String, String> step) {
    return step.outgoing().stream()
        .filter(packet -> packet.to() == peer)
        .findFirst()
        .orElseThrow()
        .bytes();
  }

  @Test
  void aPacketAtTheTillHasAlreadyLeftTheQueue() throws Exception {
    var applying = new CompletableFuture<String>();
    var resume = new CompletableFuture<Boolean>();
    var sales = new AtomicInteger();
    var slow =
        StateMachine.returningNewState(
            "Moon",
            Codec.utf8(),
            (old, name) -> {
              sales.incrementAndGet();
              applying.complete(name);
              resume.join();
              return name;
            });

    var group = Paxos.majority("orders", 3);
    var network = new RegistryNetwork();
    var names = StateMachine.returningNewState("Moon", Codec.utf8(), (old, name) -> name);
    var replies = new ArrayBlockingQueue<byte[]>(513);
    var takeover = new ArrayBlockingQueue<byte[]>(1);
    var copies = new AtomicInteger();

    try (var a = group.create(0, Journal.memory(), names);
        var b = group.createClient(1, Journal.memory(), slow, network);
        var c = group.create(2, Journal.memory(), names);
        var atA = network.bind("orders", 0, (sender, packet) -> replies.offer(packet.clone()));
        var atC = network.bind("orders", 2, (sender, packet) -> takeover.offer(packet.clone()));
        var gauge =
            recorder.observeInbox(
                Peer.COUNTER,
                () -> {
                  copies.incrementAndGet();
                  return b.inbox();
                })) {
      // A and C choose Steve. B stops to apply the first decision from A.
      var promise = c.receive(0, to(2, a.prepare()));
      a.receive(2, to(0, promise));

      var vote = c.receive(0, to(2, a.submit("Steve")));
      var decision = to(1, a.receive(2, to(0, vote)));

      try {
        network.send("orders", 0, 1, decision);
        assertEquals("Steve", applying.get(5, TimeUnit.SECONDS));

        // One offer misses the queue. C can still ask for a promise.
        for (int i = 0; i < 513; ++i) {
          network.send("orders", 0, 1, decision);
        }

        network.send("orders", 2, 1, to(1, c.prepare()));
        assertEquals(1, b.inbox().slots().refused());

        MetricReader.check(telemetry.getMetrics(), "/backlog.txt");
        assertEquals(1, copies.get());
      } finally {
        resume.complete(true);
      }

      var heard = replies.take();
      c.receive(1, takeover.take());
      assertEquals(Phase.LEADER, c.status().phase());

      for (int i = 0; i < 512; ++i) {
        assertArrayEquals(heard, replies.take());
      }

      assertEquals(1, sales.get());
      MetricReader.check(telemetry.getMetrics(), "/drained.txt");
      assertEquals(2, copies.get());
    }

    assertTrue(telemetry.getMetrics().isEmpty());
  }

  @Test
  void anUncertainWriteEndsOneSpanAndStillReachesTheCaller() {
    try (var cluster = Simulation.group("orders").voters("a", "b", "c").seed(42).open(ORDERS)) {
      var leader = cluster.awaitLeader();
      cluster.isolate(leader.localPeer());

      assertThrows(
          OutcomeUnknownException.class,
          () -> recorder.trace("registry.charge", () -> leader.submit(3L, Duration.ofMillis(20))));

      assertFailedAttempt(OutcomeUnknownException.class);
    }
  }

  @Test
  void sessionCallsKeepTheParentSpanAndLeaveTheOrderPrivate() throws InterruptedException {
    try (var cluster = Simulation.group("orders").voters("a").open(Tree.stateMachine())) {
      var service = Coordination.serve(cluster, Duration.ofSeconds(30));
      var endpoint = recorder.traceExchanges(service);
      var parent = Span.current();

      boolean sold =
          recorder.trace(
              "registry.file",
              () -> {
                try (var session = Coordination.connect(endpoint, cluster::nowMillis)) {
                  return session.node("/name", Codec.utf8()).create("Steve");
                }
              });
      assertTrue(sold);
      assertSame(parent, Span.current());

      // Opening the session, creating the node and closing the session each took one exchange.
      var spans = telemetry.getSpans();
      assertEquals(4, spans.size());
      var order = spans.getLast();
      assertEquals("registry.file", order.getName());
      for (var exchange : spans.subList(0, 3)) {
        assertEquals("quorumkit.coordination.exchange", exchange.getName());
        assertEquals(order.getSpanId(), exchange.getParentSpanId());
        assertTrue(exchange.getAttributes().isEmpty());
        assertTrue(exchange.getEvents().isEmpty());
      }
    }
  }

  @Test
  void interruptionPassesThroughTheEndpointWithoutARetry() {
    var interrupted = new InterruptedException("private message");
    var budget = Duration.ofMillis(50);
    var endpoint =
        recorder.traceExchanges((request, timeout) -> {
          assertEquals("request", request);
          assertEquals(budget, timeout);
          throw interrupted;
        });

    assertSame(
        interrupted,
        assertThrows(InterruptedException.class, () -> endpoint.exchange("request", budget)));
    assertFailedAttempt(InterruptedException.class);
  }

  private static void assertFailedAttempt(Class<? extends Exception> failure) {
    var spans = telemetry.getSpans();
    assertEquals(1, spans.size());

    var attempt = spans.getFirst();
    assertEquals(StatusCode.ERROR, attempt.getStatus().getStatusCode());
    assertTrue(attempt.getStatus().getDescription().isEmpty());
    assertTrue(attempt.getEvents().isEmpty());
    assertEquals(
        Map.of(AttributeKey.stringKey("error.type"), failure.getName()),
        attempt.getAttributes().asMap());
  }
}
