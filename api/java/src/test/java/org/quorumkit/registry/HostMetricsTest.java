package org.quorumkit.registry;

import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import io.opentelemetry.sdk.OpenTelemetrySdk;
import io.opentelemetry.sdk.metrics.SdkMeterProvider;
import io.opentelemetry.sdk.testing.exporter.InMemoryMetricReader;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.List;
import java.util.Optional;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.Executors;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicLong;
import org.jspecify.annotations.NullMarked;
import org.jspecify.annotations.Nullable;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.Timeout;
import org.quorumkit.abd.Abd;
import org.quorumkit.abd.Request;
import org.quorumkit.abd.Store;
import org.quorumkit.abd.Tag;
import org.quorumkit.abd.WriteReceipt;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.paxos.Journal;
import org.quorumkit.paxos.Paxos;
import org.quorumkit.registry.HostMetrics.Batch;
import org.quorumkit.registry.HostMetrics.Protocol;

/// A loses B's reply. Will the retry put another vote on disk? Follow the same two voters as
/// `observe_io.cpp`. Expect one vote on each disk. Only the test keeps packet and disk bytes.
@NullMarked
@Timeout(20)
class HostMetricsTest {
  private enum Event {
    QUEUED,
    DROPPED,
    SAVE
  }

  private record Entry(Event event, ByteBuffer bytes) {}

  private static final class Host {
    private final List<Entry> history = new ArrayList<>();
    private final @Nullable Batch batch;

    Host(@Nullable Batch batch) {
      this.batch = batch;
    }

    byte[] send(org.quorumkit.abd.Step<String> step, int to, boolean queued) {
      assertEquals(1, step.outgoing().size());
      var packet = step.outgoing().getFirst();
      assertEquals(to, packet.to());
      return send(packet.bytes(), queued);
    }

    byte[] send(org.quorumkit.paxos.Step<String, String> step, int to, boolean queued) {
      assertEquals(1, step.outgoing().size());
      var packet = step.outgoing().getFirst();
      assertEquals(to, packet.to());
      return send(packet.bytes(), queued);
    }

    private byte[] send(byte[] packet, boolean queued) {
      var event = queued ? Event.QUEUED : Event.DROPPED;
      history.add(new Entry(event, ByteBuffer.wrap(packet)));

      if (batch != null) {
        batch.packet(packet.length, queued);
      }

      return packet.clone();
    }

    void save(byte[] bytes, HostMetrics.Write write) throws IOException {
      history.add(new Entry(Event.SAVE, ByteBuffer.wrap(bytes.clone())));

      if (batch == null) {
        write.run();
      } else {
        batch.save(bytes.length, write);
      }
    }
  }

  private static final class Door extends Store {
    private final Store disk = Store.inMemory();
    private final Host host;
    private final boolean lose;

    Door(Host host, boolean lose) {
      this.host = host;
      this.lose = lose;
    }

    @Override
    public Optional<Image> load() throws IOException {
      return disk.load();
    }

    @Override
    public void save(Image image) throws IOException {
      host.save(
          image.bytes(),
          () -> {
            disk.save(image);
            if (lose && image.generation() == 2) {
              throw new IOException("Lost disk reply");
            }
          });
    }
  }

  private static List<Entry> sign(@Nullable Batch batch, int losses) throws IOException {
    var host = new Host(batch);
    var group = Abd.singleWriter("sign", 2, 0);
    var first = new Door(host, /* lose= */ false);
    var second = new Door(host, /* lose= */ true);

    try (var a = group.create(0, first, "Gale", Codec.utf8())) {
      try (var b = group.create(1, second, "Gale", Codec.utf8())) {
        var attempt = a.beginWrite("Steve");
        var copy = host.send(attempt, 1, /* queued= */ false);
        for (int i = 1; i < losses; ++i) {
          assertArrayEquals(copy, host.send(a.retry(), 1, /* queued= */ false));
        }

        var sent = host.send(a.retry(), 1, /* queued= */ true);
        var failure = assertThrows(IOException.class, () -> b.receive(0, sent));
        assertEquals("Lost disk reply", failure.getMessage());
        assertEquals(attempt.started(), a.status().pending());
      }

      try (var back = group.reopen(1, second, "Gale", Codec.utf8())) {
        var ack = back.receive(0, host.send(a.retry(), 1, /* queued= */ true));
        var answer = a.receive(1, host.send(ack, 0, /* queued= */ true));
        var receipt = new WriteReceipt(new Request(0, 1), new Tag(1, 0));
        assertEquals(receipt, answer.written().orElseThrow());
        assertTrue(a.status().pending().isEmpty());
        assertEquals(receipt.tag(), back.status().local());
      }
    }

    return host.history;
  }

  private static final class Notebook implements Journal.Storage {
    private final Journal.Storage disk = Journal.memory();
    private final Host host;

    Notebook(Host host) {
      this.host = host;
    }

    @Override
    public Optional<Journal.Contents> load() throws IOException {
      return disk.load();
    }

    @Override
    public void save(Journal.Cursor next, byte[] data) throws IOException {
      host.save(data, () -> disk.save(next, data));
    }
  }

  private static List<Entry> till(@Nullable Batch batch) throws IOException {
    var host = new Host(batch);
    var group = Paxos.majority("till", 2);
    var first = new Notebook(host);
    var second = new Notebook(host);
    var machine = StateMachine.returningNewState("Gale", Codec.utf8(), (old, name) -> name);

    try (var a = group.create(0, first, machine);
        var b = group.create(1, second, machine)) {
      var promise = b.receive(0, host.send(a.prepare(), 1, /* queued= */ true));
      assertTrue(a.receive(1, host.send(promise, 0, /* queued= */ true)).outgoing().isEmpty());

      var attempt = a.submit("Steve");
      var vote = b.receive(0, host.send(attempt, 1, /* queued= */ true));
      var lost = host.send(vote, 0, /* queued= */ false);
      var again = b.receive(0, host.send(a.retry(), 1, /* queued= */ true));
      var reply = host.send(again, 0, /* queued= */ true);
      assertArrayEquals(lost, reply);
      assertEquals(3, second.load().orElseThrow().cursor().sequence());

      var decision = a.receive(1, reply);
      var heard = b.receive(0, host.send(decision, 1, /* queued= */ true));
      assertTrue(a.receive(1, host.send(heard, 0, /* queued= */ true)).outgoing().isEmpty());

      for (var step : List.of(decision, heard)) {
        assertEquals(1, step.applied().size());
        var applied = step.applied().getFirst();
        assertEquals(attempt.submittedSlot(), applied.slot());
        assertEquals("Steve", applied.result());
      }

      assertEquals(1, a.status().delivered());
      assertEquals(1, b.status().delivered());
    }

    return host.history;
  }

  private static Batch batch(Protocol protocol) {
    var now = new AtomicLong();
    return new Batch(protocol, () -> now.getAndAdd(125_000_000));
  }

  @Test
  void aStalledExporterLosesEightSamplesAndNoVotes() throws Exception {
    var reader = InMemoryMetricReader.create();
    var provider = SdkMeterProvider.builder().registerMetricReader(reader).build();
    try (var telemetry = OpenTelemetrySdk.builder().setMeterProvider(provider).build();
        var workers = Executors.newVirtualThreadPerTaskExecutor()) {
      var reporter = new HostMetrics(telemetry);
      var door = batch(Protocol.ABD);
      var orders = batch(Protocol.PAXOS);
      assertEquals(sign(null, 1), sign(door, 1));
      assertEquals(till(null), till(orders));

      var nextDoor = batch(Protocol.ABD);
      var nextOrders = batch(Protocol.PAXOS);
      var exporting = new CompletableFuture<Boolean>();
      var resume = new CompletableFuture<Boolean>();

      var worker =
          workers.submit(() -> {
            reporter.record(door);
            reporter.record(orders);
            var rows = reader.collectAllMetrics();

            exporting.complete(true);
            resume.join();
            MetricReader.check(rows, "/io.txt");

            reporter.record(nextDoor);
            reporter.record(nextOrders);
            MetricReader.check(reader.collectAllMetrics(), "/stalled.txt");
            return true;
          });

      // The exporter has the first batch. Each owner has room for sixteen more samples.
      try {
        exporting.get(5, TimeUnit.SECONDS);
        assertEquals(sign(null, 17), sign(nextDoor, 17));
        assertEquals(till(null), till(nextOrders));
      } finally {
        resume.complete(true);
      }

      assertTrue(worker.get());
    }
  }
}
