package org.quorumkit.shop;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertSame;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import io.opentelemetry.api.common.AttributeKey;
import io.opentelemetry.api.common.Attributes;
import io.opentelemetry.api.trace.Span;
import io.opentelemetry.api.trace.StatusCode;
import io.opentelemetry.sdk.testing.junit5.OpenTelemetryExtension;
import java.time.Duration;
import java.util.HashMap;
import java.util.Map;
import java.util.Set;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.Timeout;
import org.junit.jupiter.api.extension.RegisterExtension;
import org.quorumkit.coordination.Coordination;
import org.quorumkit.coordination.Tree;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.raft.OutcomeUnknownException;
import org.quorumkit.raft.Simulation;

@NullMarked
@Timeout(20)
class ShopTelemetryTest {
  @RegisterExtension
  static final OpenTelemetryExtension telemetry = OpenTelemetryExtension.create();

  private static final StateMachine<Long, Long, Long> ORDERS =
      StateMachine.returningNewState(0L, Codec.int64(), Long::sum).snapshotsWith(Codec.int64());

  private final ShopTelemetry shop = new ShopTelemetry(telemetry.getOpenTelemetry());

  @Test
  void oneRegistrationFollowsTheElectionAndStopsWithTheReplica() throws InterruptedException {
    var labels = Attributes.of(AttributeKey.stringKey("Peer"), "counter");
    try (var cluster = Simulation.group("orders").voters("a").open(ORDERS)) {
      var peer = cluster.peer("a");
      try (var registration = shop.observe(peer, "counter")) {
        assertEquals(
            0L, gauges(labels).getOrDefault("ExampleApplication.QuorumKit.RaftIsLeader", -1L));
        assertEquals(0L, cluster.nowMillis());

        cluster.awaitLeader();
        assertEquals(3L, shop.trace("shop.sell", () -> peer.submit(3L)));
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
      try (var registration = shop.observe(peer, "counter")) {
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
        var counter = shop.observe(cluster.peer("a"), "counter");
        var printer = shop.observe(cluster.peer("b"), "printer")) {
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
  void anUncertainWriteEndsOneSpanAndStillReachesTheCaller() {
    try (var cluster = Simulation.group("orders").voters("a", "b", "c").seed(42).open(ORDERS)) {
      var leader = cluster.awaitLeader();
      cluster.isolate(leader.localPeer());

      assertThrows(
          OutcomeUnknownException.class,
          () -> shop.trace("shop.sell", () -> leader.submit(3L, Duration.ofMillis(20))));

      assertFailedAttempt(OutcomeUnknownException.class);
    }
  }

  @Test
  void sessionCallsKeepTheParentSpanAndLeaveTheOrderPrivate() throws InterruptedException {
    try (var cluster = Simulation.group("orders").voters("a").open(Tree.stateMachine())) {
      var service = Coordination.serve(cluster, Duration.ofSeconds(30));
      var endpoint = shop.traceExchanges(service);
      var parent = Span.current();

      boolean sold =
          shop.trace(
              "shop.order",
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
      assertEquals("shop.order", order.getName());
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
        shop.traceExchanges((request, timeout) -> {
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
