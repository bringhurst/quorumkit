package org.quorumkit.registry;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertThrowsExactly;
import static org.junit.jupiter.api.Assertions.assertTrue;

import io.opentelemetry.api.common.AttributeKey;
import io.opentelemetry.api.common.Attributes;
import io.opentelemetry.sdk.OpenTelemetrySdk;
import io.opentelemetry.sdk.metrics.SdkMeterProvider;
import io.opentelemetry.sdk.testing.exporter.InMemoryMetricReader;
import java.io.IOException;
import java.time.Duration;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.Optional;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.Executors;
import java.util.concurrent.TimeoutException;
import java.util.concurrent.atomic.AtomicLong;
import org.jspecify.annotations.NullMarked;
import org.jspecify.annotations.Nullable;
import org.junit.jupiter.api.AfterEach;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.Timeout;
import org.quorumkit.abd.Abd;
import org.quorumkit.abd.Client;
import org.quorumkit.abd.Store;
import org.quorumkit.abd.WriteUnknownException;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.paxos.Journal;
import org.quorumkit.paxos.Paxos;
import org.quorumkit.raft.Raft;
import org.quorumkit.raft.RejectedException;
import org.quorumkit.raft.Simulation;
import org.quorumkit.registry.Cashiers.InterruptedSaleException;
import org.quorumkit.registry.Cashiers.SaleUnknownException;
import org.quorumkit.registry.Till.Order;
import org.quorumkit.registry.Till.Receipt;
import org.quorumkit.registry.Till.Refusal;

@NullMarked
@Timeout(20)
class CheckoutMetricsTest {
  private static final Duration WAIT = Duration.ofSeconds(5);
  private static final Order ADA = new Order("Ada", 7, "Steve");

  // Predict a quarter second per call. A simulated election can take any number of ticks.
  private final AtomicLong now = new AtomicLong();
  private final InMemoryMetricReader reader = InMemoryMetricReader.create();
  private final OpenTelemetrySdk telemetry =
      OpenTelemetrySdk.builder()
          .setMeterProvider(SdkMeterProvider.builder().registerMetricReader(reader).build())
          .build();
  private final CheckoutMetrics shop =
      new CheckoutMetrics(telemetry, () -> now.getAndAdd(250_000_000));

  @AfterEach
  void close() {
    telemetry.close();
  }

  private static Attributes labels(String protocol, String operation, String outcome) {
    return Attributes.of(
        AttributeKey.stringKey("Protocol"), protocol,
        AttributeKey.stringKey("Operation"), operation,
        AttributeKey.stringKey("Outcome"), outcome);
  }

  private void check(Map<Attributes, Long> expected) {
    var calls = new HashMap<Attributes, Long>();
    var durations = new HashMap<Attributes, Long>();
    var metrics = reader.collectAllMetrics();
    assertEquals(2, metrics.size());

    for (var metric : metrics) {
      switch (metric.getName()) {
        case "ExampleApplication.QuorumKit.Calls" -> {
          assertEquals("{call}", metric.getUnit());
          assertTrue(metric.getLongSumData().isMonotonic());
          for (var point : metric.getLongSumData().getPoints()) {
            calls.put(point.getAttributes(), point.getValue());
          }
        }
        case "ExampleApplication.QuorumKit.CallDuration" -> {
          assertEquals("s", metric.getUnit());
          for (var point : metric.getHistogramData().getPoints()) {
            assertEquals(point.getCount() * 0.25, point.getSum());
            durations.put(point.getAttributes(), point.getCount());
          }
        }
        default -> throw new AssertionError(metric.getName());
      }
    }

    assertEquals(expected, calls);
    assertEquals(expected, durations);
  }

  @Test
  void aRetryAndARefusalAtTheTillBothReturnAnAnswer() throws Exception {
    var network = new RegistryNetwork();
    var names = StateMachine.returningNewState("Moon", Codec.utf8(), (old, name) -> name);
    try (var door =
            Abd.singleWriter("sign", 1, 0)
                .createClient(0, Store.inMemory(), "Moon", Codec.utf8(), network);
        var sign = Raft.inMemory("other").open(names);
        var orders =
            Paxos.majority("orders", 1).createClient(0, Journal.memory(), Till.machine(), network);
        var gifts = Raft.inMemory("gifts").open(Till.machine())) {
      assertEquals("Moon", shop.sign(sign).read(WAIT));
      assertEquals(1, shop.write(door, "Steve", WAIT).request().sequence());
      assertEquals("Steve", shop.sign(door).read(WAIT));

      for (var book : List.of(shop.orders(orders), shop.orders(gifts))) {
        assertEquals(new Receipt(ADA, 99), book.submit(ADA, WAIT));
        assertEquals(new Receipt(ADA, 99), book.submit(ADA, WAIT));
        assertEquals(Refusal.NUMBER_IN_USE, book.submit(new Order("Ada", 7, "Shirley"), WAIT));
        assertThrows(TimeoutException.class, () -> book.submit(ADA, Duration.ZERO));
      }
    }

    check(
        Map.of(
            labels("ABD", "Read", "Success"), 1L,
            labels("ABD", "Write", "Success"), 1L,
            labels("Raft", "Read", "Success"), 1L,
            labels("Raft", "Submit", "Success"), 3L,
            labels("Paxos", "Submit", "Success"), 3L,
            labels("Raft", "Submit", "Timeout"), 1L,
            labels("Paxos", "Submit", "Timeout"), 1L));
  }

  @Test
  void onlyTheLeaderCanLoseAReceipt() throws Exception {
    try (var cluster =
        Simulation.group("orders").voters("a", "b", "c").seed(42).open(Till.machine())) {
      var leader = cluster.awaitLeader();
      var follower = cluster.peer(leader.localPeer().equals("a") ? "b" : "a");
      assertThrows(RejectedException.class, () -> shop.orders(follower).submit(ADA, WAIT));

      cluster.isolate(leader.localPeer());
      assertThrows(
          SaleUnknownException.class, () -> shop.orders(leader).submit(ADA, Duration.ofMillis(20)));
    }

    check(Map.of(labels("Raft", "Submit", "Refused"), 1L, labels("Raft", "Submit", "Unknown"), 1L));
  }

  private void loseDiskReply(Abd group, Store disk, RegistryNetwork network) throws Exception {
    var failing =
        new Store() {
          @Override
          public Optional<Image> load() throws IOException {
            return disk.load();
          }

          @Override
          public void save(Image image) throws IOException {
            disk.save(image);
            if (image.generation() == 2) {
              throw new IOException("Private disk details");
            }
          }
        };

    try (var door = group.createClient(0, failing, "Moon", Codec.utf8(), network)) {
      assertThrows(WriteUnknownException.class, () -> shop.write(door, "Steve", WAIT));
      assertThrows(IllegalStateException.class, () -> shop.sign(door).read(WAIT));
    }
  }

  @Test
  void aLostDiskReplyCanLeaveTheNewNameOnTheSign() throws Exception {
    var disk = Store.inMemory();
    var network = new RegistryNetwork();
    var group = Abd.singleWriter("door", 1, 0);
    loseDiskReply(group, disk, network);

    try (var back = group.reopenClient(0, disk, "Moon", Codec.utf8(), network)) {
      assertEquals("Steve", shop.sign(back).read(WAIT));
    }

    check(
        Map.of(
            labels("ABD", "Write", "Unknown"),
            1L,
            labels("ABD", "Read", "Failed"),
            1L,
            labels("ABD", "Read", "Success"),
            1L));
  }

  private void interruptRead(Client<String> door) throws Exception {
    try (var callers = Executors.newVirtualThreadPerTaskExecutor()) {
      var caller = new CompletableFuture<Thread>();
      var start = new CompletableFuture<Duration>();
      var interrupted =
          callers.submit(() -> {
            caller.complete(Thread.currentThread());
            var time = start.join();

            assertThrowsExactly(InterruptedException.class, () -> shop.sign(door).read(time));
            return Thread.currentThread().isInterrupted();
          });

      caller.get().interrupt();
      start.complete(WAIT);
      assertTrue(interrupted.get());
    }
  }

  @Test
  void leaveBeforeAdmission() throws Exception {
    try (var door =
        Abd.singleWriter("sign", 1, 0)
            .createClient(0, Store.inMemory(), "Moon", Codec.utf8(), new RegistryNetwork())) {
      interruptRead(door);
    }

    check(Map.of(labels("ABD", "Read", "Interrupted"), 1L));
  }

  @Test
  void bothReadersSeeThirteenCallsAndTwoLostReplies() throws Exception {
    var network = new RegistryNetwork();
    var disk = Store.inMemory();
    var group = Abd.singleWriter("sign", 1, 0);
    loseDiskReply(group, disk, network);

    try (var back = group.reopenClient(0, disk, "Moon", Codec.utf8(), network)) {
      interruptRead(back);
      assertEquals("Steve", shop.sign(back).read(WAIT));
      assertEquals(2, shop.write(back, "Shirley", WAIT).tag().counter());
    }

    var receipt = new Receipt(ADA, 99);
    try (var cluster =
        Simulation.group("orders").voters("a", "b", "c").seed(42).open(Till.machine())) {
      var leader = cluster.awaitLeader();
      var follower = cluster.peer(leader.localPeer().equals("a") ? "b" : "a");
      assertThrows(RejectedException.class, () -> shop.orders(follower).submit(ADA, WAIT));

      // The first round trip needs at least two ticks. Let the order finish during the read.
      var book = shop.orders(leader);
      assertThrows(SaleUnknownException.class, () -> book.submit(ADA, Duration.ofMillis(1)));
      assertEquals(99, shop.balance(leader, WAIT));
      assertEquals(receipt, book.submit(ADA, WAIT));
    }

    try (var gifts =
        Paxos.majority("gifts", 1).createClient(0, Journal.memory(), Till.machine(), network)) {
      var book = shop.orders(gifts);
      assertThrows(TimeoutException.class, () -> book.submit(ADA, Duration.ZERO));
      assertEquals(receipt, book.submit(ADA, WAIT));
      assertEquals(receipt, book.submit(ADA, WAIT));
      assertEquals(99, shop.balance(gifts, WAIT));
    }

    MetricReader.check(reader.collectAllMetrics(), "/calls.txt");
  }

  @Test
  void finishingAfterAnInterruptionAddsNoSecondSample() throws Exception {
    var applying = new CompletableFuture<Order>();
    var resume = new CompletableFuture<@Nullable Void>();
    var till = Till.machine();
    var slow =
        StateMachine.returningCustomResult(
            till.initialState(),
            till.commands(),
            (state, order) -> {
              applying.complete(order);
              resume.join();
              return till.apply(state, order);
            });

    var caller = new CompletableFuture<Thread>();
    try (var orders =
            Paxos.majority("orders", 1)
                .createClient(0, Journal.memory(), slow, new RegistryNetwork());
        var callers = Executors.newVirtualThreadPerTaskExecutor()) {
      var interrupted =
          callers.submit(() -> {
            caller.complete(Thread.currentThread());
            assertThrowsExactly(
                InterruptedSaleException.class, () -> shop.orders(orders).submit(ADA, WAIT));
            return Thread.currentThread().isInterrupted();
          });

      try {
        assertEquals(ADA, applying.get());
        caller.get().interrupt();
        assertTrue(interrupted.get());
        check(Map.of(labels("Paxos", "Submit", "Unknown"), 1L));
      } finally {
        resume.complete(null);
      }
    }

    check(Map.of(labels("Paxos", "Submit", "Unknown"), 1L));
  }

  @Test
  void differentNamesAndGroupsShareOneSeries() throws Exception {
    var network = new RegistryNetwork();
    for (int group = 0; group < 12; group++) {
      try (var door =
          Abd.singleWriter("sign" + group, 1, 0)
              .createClient(0, Store.inMemory(), "Moon", Codec.utf8(), network)) {
        for (int number = 0; number < 20; number++) {
          shop.write(door, "Name" + number, WAIT);
        }
      }
    }

    check(Map.of(labels("ABD", "Write", "Success"), 240L));
  }
}
