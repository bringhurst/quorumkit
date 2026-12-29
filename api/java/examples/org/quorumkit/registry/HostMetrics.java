package org.quorumkit.registry;

import io.opentelemetry.api.OpenTelemetry;
import io.opentelemetry.api.common.AttributeKey;
import io.opentelemetry.api.common.Attributes;
import io.opentelemetry.api.metrics.DoubleHistogram;
import io.opentelemetry.api.metrics.LongCounter;
import java.io.IOException;
import java.util.ArrayList;
import java.util.List;
import java.util.function.LongSupplier;
import org.jspecify.annotations.NullMarked;

/// The exporter stops reading. Can B still vote? Give the owner room for sixteen samples. Count any
/// it has to skip. Hand the finished batch to the reporter between driver calls.
@NullMarked
final class HostMetrics {
  enum Protocol {
    ABD("ABD"),
    PAXOS("Paxos");

    private final String name;

    Protocol(String name) {
      this.name = name;
    }
  }

  private enum Kind {
    SENT,
    DROPPED,
    SAVED,
    FAILED
  }

  private record Sample(Kind kind, int bytes, long elapsed) {}

  @FunctionalInterface
  interface Write {
    void run() throws IOException;
  }

  /// One owner thread. Start a new batch after handing this one to the reporter.
  static final class Batch {
    private static final int CAPACITY = 16;

    private final List<Sample> samples = new ArrayList<>(CAPACITY);
    private final Protocol protocol;
    private final LongSupplier now;
    private long dropped;

    Batch(Protocol protocol) {
      this(protocol, System::nanoTime);
    }

    Batch(Protocol protocol, LongSupplier now) {
      this.protocol = protocol;
      this.now = now;
    }

    void packet(int bytes, boolean queued) {
      add(queued ? Kind.SENT : Kind.DROPPED, bytes, 0);
    }

    /// Include every sync. The driver must see the original failure even when the batch fills up.
    void save(int bytes, Write write) throws IOException {
      long start = now.getAsLong();
      try {
        write.run();
      } catch (IOException | RuntimeException | Error failure) {
        add(Kind.FAILED, bytes, now.getAsLong() - start);
        throw failure;
      }

      add(Kind.SAVED, bytes, now.getAsLong() - start);
    }

    private void add(Kind kind, int bytes, long elapsed) {
      if (samples.size() < CAPACITY) {
        samples.add(new Sample(kind, bytes, elapsed));
      } else if (dropped < Long.MAX_VALUE) {
        dropped++;
      }
    }
  }

  private static final String PREFIX = "ExampleApplication.QuorumKit.";
  private static final AttributeKey<String> PROTOCOL = AttributeKey.stringKey("Protocol");
  private static final AttributeKey<String> OUTCOME = AttributeKey.stringKey("Outcome");

  private final LongCounter packets;
  private final LongCounter sent;
  private final LongCounter refused;
  private final LongCounter lost;
  private final LongCounter saved;
  private final DoubleHistogram duration;

  HostMetrics(OpenTelemetry telemetry) {
    var meter = telemetry.getMeter("org.quorumkit.registry");

    packets = meter.counterBuilder(PREFIX + "PacketsSent").setUnit("{packet}").build();
    sent = meter.counterBuilder(PREFIX + "PacketBytesSent").setUnit("By").build();
    refused = meter.counterBuilder(PREFIX + "PacketOffersDropped").setUnit("{packet}").build();
    lost = meter.counterBuilder(PREFIX + "SamplesDropped").setUnit("{sample}").build();
    saved = meter.counterBuilder(PREFIX + "SaveBytes").setUnit("By").build();
    duration = meter.histogramBuilder(PREFIX + "SaveDuration").setUnit("s").build();
  }

  /// Run once per batch on the reporter thread. The application owns the meter.
  void record(Batch batch) {
    var protocol = Attributes.of(PROTOCOL, batch.protocol.name);

    for (var sample : batch.samples) {
      switch (sample.kind()) {
        case SENT, DROPPED -> {
          packets.add(1, protocol);
          sent.add(sample.bytes(), protocol);

          if (sample.kind() == Kind.DROPPED) {
            refused.add(1, protocol);
          }
        }
        case SAVED, FAILED -> {
          var outcome = sample.kind() == Kind.SAVED ? "Success" : "Failed";
          var labels = Attributes.of(PROTOCOL, batch.protocol.name, OUTCOME, outcome);

          saved.add(sample.bytes(), labels);
          duration.record(sample.elapsed() / 1_000_000_000.0, labels);
        }
      }
    }

    if (batch.dropped != 0) {
      lost.add(batch.dropped, protocol);
    }
  }
}
