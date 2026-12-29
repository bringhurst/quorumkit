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
import org.quorumkit.registry.Cashiers.ChargeUnknownException;
import org.quorumkit.registry.Cashiers.InterruptedChargeException;
import org.quorumkit.registry.Till.Receipt;
import org.quorumkit.registry.Till.Refusal;
import org.quorumkit.registry.Till.Request;

@NullMarked
@Timeout(20)
class CheckoutMetricsTest {
  private static final Duration WAIT = Duration.ofSeconds(5);
  private static final Request ALICE = new Request("Alice", 7, "Steve");

  // Predict a quarter second per call. A simulated election can take any number of ticks.
  private final AtomicLong now = new AtomicLong();
  private final InMemoryMetricReader reader = InMemoryMetricReader.create();
  private final OpenTelemetrySdk telemetry =
      OpenTelemetrySdk.builder()
          .setMeterProvider(SdkMeterProvider.builder().registerMetricReader(reader).build())
          .build();
  private final CheckoutMetrics metrics =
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
    var names = StateMachine.returningNewState("Gale", Codec.utf8(), (old, name) -> name);
    try (var door =
            Abd.singleWriter("sign", 1, 0)
                .createClient(0, Store.inMemory(), "Gale", Codec.utf8(), network);
        var sign = Raft.inMemory("other").open(names);
        var fees =
            Paxos.majority("fees", 1).createClient(0, Journal.memory(), Till.machine(), network);
        var copies = Raft.inMemory("copies").open(Till.machine())) {
      assertEquals("Gale", metrics.sign(sign).read(WAIT));
      assertEquals(1, metrics.write(door, "Steve", WAIT).request().sequence());
      assertEquals("Steve", metrics.sign(door).read(WAIT));

      for (var book : List.of(metrics.fees(fees), metrics.fees(copies))) {
        assertEquals(new Receipt(ALICE, 99), book.submit(ALICE, WAIT));
        assertEquals(new Receipt(ALICE, 99), book.submit(ALICE, WAIT));
        assertEquals(Refusal.NUMBER_IN_USE, book.submit(new Request("Alice", 7, "Shirley"), WAIT));
        assertThrows(TimeoutException.class, () -> book.submit(ALICE, Duration.ZERO));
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
        Simulation.group("fees").voters("a", "b", "c").seed(42).open(Till.machine())) {
      var leader = cluster.awaitLeader();
      var follower = cluster.peer(leader.localPeer().equals("a") ? "b" : "a");
      assertThrows(RejectedException.class, () -> metrics.fees(follower).submit(ALICE, WAIT));

      cluster.isolate(leader.localPeer());
      assertThrows(
          ChargeUnknownException.class,
          () -> metrics.fees(leader).submit(ALICE, Duration.ofMillis(20)));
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

    try (var door = group.createClient(0, failing, "Gale", Codec.utf8(), network)) {
      assertThrows(WriteUnknownException.class, () -> metrics.write(door, "Steve", WAIT));
      assertThrows(IllegalStateException.class, () -> metrics.sign(door).read(WAIT));
    }
  }

  @Test
  void aLostDiskReplyCanLeaveTheNewNameOnTheSign() throws Exception {
    var disk = Store.inMemory();
    var network = new RegistryNetwork();
    var group = Abd.singleWriter("door", 1, 0);
    loseDiskReply(group, disk, network);

    try (var back = group.reopenClient(0, disk, "Gale", Codec.utf8(), network)) {
      assertEquals("Steve", metrics.sign(back).read(WAIT));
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

            assertThrowsExactly(InterruptedException.class, () -> metrics.sign(door).read(time));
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
            .createClient(0, Store.inMemory(), "Gale", Codec.utf8(), new RegistryNetwork())) {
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

    try (var back = group.reopenClient(0, disk, "Gale", Codec.utf8(), network)) {
      interruptRead(back);
      assertEquals("Steve", metrics.sign(back).read(WAIT));
      assertEquals(2, metrics.write(back, "Shirley", WAIT).tag().counter());
    }

    var receipt = new Receipt(ALICE, 99);
    try (var cluster =
        Simulation.group("fees").voters("a", "b", "c").seed(42).open(Till.machine())) {
      var leader = cluster.awaitLeader();
      var follower = cluster.peer(leader.localPeer().equals("a") ? "b" : "a");
      assertThrows(RejectedException.class, () -> metrics.fees(follower).submit(ALICE, WAIT));

      // The first round trip needs at least two ticks. Let the request finish during the read.
      var book = metrics.fees(leader);
      assertThrows(ChargeUnknownException.class, () -> book.submit(ALICE, Duration.ofMillis(1)));
      assertEquals(99, metrics.balance(leader, WAIT));
      assertEquals(receipt, book.submit(ALICE, WAIT));
    }

    try (var copies =
        Paxos.majority("copies", 1).createClient(0, Journal.memory(), Till.machine(), network)) {
      var book = metrics.fees(copies);
      assertThrows(TimeoutException.class, () -> book.submit(ALICE, Duration.ZERO));
      assertEquals(receipt, book.submit(ALICE, WAIT));
      assertEquals(receipt, book.submit(ALICE, WAIT));
      assertEquals(99, metrics.balance(copies, WAIT));
    }

    MetricReader.check(reader.collectAllMetrics(), "/calls.txt");
  }

  @Test
  void finishingAfterAnInterruptionAddsNoSecondSample() throws Exception {
    var applying = new CompletableFuture<Request>();
    var resume = new CompletableFuture<@Nullable Void>();
    var till = Till.machine();
    var slow =
        StateMachine.returningCustomResult(
            till.initialState(),
            till.commands(),
            (state, request) -> {
              applying.complete(request);
              resume.join();
              return till.apply(state, request);
            });

    var caller = new CompletableFuture<Thread>();
    try (var fees =
            Paxos.majority("fees", 1)
                .createClient(0, Journal.memory(), slow, new RegistryNetwork());
        var callers = Executors.newVirtualThreadPerTaskExecutor()) {
      var interrupted =
          callers.submit(() -> {
            caller.complete(Thread.currentThread());
            assertThrowsExactly(
                InterruptedChargeException.class, () -> metrics.fees(fees).submit(ALICE, WAIT));
            return Thread.currentThread().isInterrupted();
          });

      try {
        assertEquals(ALICE, applying.get());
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
              .createClient(0, Store.inMemory(), "Gale", Codec.utf8(), network)) {
        for (int number = 0; number < 20; number++) {
          metrics.write(door, "Name" + number, WAIT);
        }
      }
    }

    check(Map.of(labels("ABD", "Write", "Success"), 240L));
  }
}
