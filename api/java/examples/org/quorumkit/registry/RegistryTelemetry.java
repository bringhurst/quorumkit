package org.quorumkit.registry;

import io.opentelemetry.api.OpenTelemetry;
import io.opentelemetry.api.common.AttributeKey;
import io.opentelemetry.api.common.Attributes;
import io.opentelemetry.api.metrics.BatchCallback;
import io.opentelemetry.api.metrics.Meter;
import io.opentelemetry.api.metrics.ObservableLongMeasurement;
import io.opentelemetry.api.metrics.ObservableMeasurement;
import io.opentelemetry.api.trace.StatusCode;
import io.opentelemetry.api.trace.Tracer;
import java.util.EnumSet;
import java.util.function.Supplier;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.coordination.Coordination;
import org.quorumkit.paxos.InboxStatus;
import org.quorumkit.raft.Status;

/// How long did Alice wait for a receipt? A follower can replay the charge tomorrow during
/// recovery. Time the call on Alice's thread. Let the metrics reader sample each peer separately.
@NullMarked
final class RegistryTelemetry {
  @FunctionalInterface
  interface Call<T> {
    T run() throws InterruptedException;
  }

  enum Peer {
    COUNTER("counter"),
    PRINTER("printer");

    private final String alias;

    Peer(String alias) {
      this.alias = alias;
    }

    Attributes labels() {
      return Attributes.of(AttributeKey.stringKey("Peer"), alias);
    }
  }

  private static final String METRIC_PREFIX = "ExampleApplication.QuorumKit.";

  private final EnumSet<Peer> active = EnumSet.noneOf(Peer.class);
  private final Meter meter;
  private final Tracer tracer;

  RegistryTelemetry(OpenTelemetry telemetry) {
    meter = telemetry.getMeter("org.quorumkit.registry");
    tracer = telemetry.getTracer("org.quorumkit.registry");
  }

  private ObservableLongMeasurement gauge(String name, String unit) {
    return meter.gaugeBuilder(METRIC_PREFIX + name).setUnit(unit).ofLongs().buildObserver();
  }

  /// Use `replica::status` to read the latest view from the owner thread. Give each chart one
  /// source. Close the registration before closing the replica or reusing its alias.
  BatchCallback observe(Peer peer, Supplier<Status> view) {
    var labels = peer.labels();
    var term = gauge("RaftTerm", "{term}");
    var leader = gauge("RaftIsLeader", "1");
    var lag = gauge("RaftApplyLag", "{entry}");
    var snapshot = gauge("RaftSnapshotIndex", "{index}");

    return register(
        peer,
        () -> {
          // Two status calls could straddle an election. Read one view for all four gauges.
          Status status;
          try {
            status = view.get();
          } catch (IllegalStateException closed) {
            // A collection already in progress can race with shutdown. Skip this sample.
            return;
          }

          term.record(fit(status.term()), labels);
          leader.record(status.role() == Status.Role.LEADER ? 1 : 0, labels);
          lag.record(applyLag(status.commitIndex(), status.appliedIndex()), labels);
          snapshot.record(fit(status.snapshotIndex()), labels);
        },
        term,
        leader,
        lag,
        snapshot);
  }

  /// Use `client::inbox` for both readings. A packet already in the driver's hands has left the
  /// queue. A retry can put another copy in line.
  BatchCallback observeInbox(Peer peer, Supplier<InboxStatus> view) {
    var depth = gauge("QueueDepth", "{packet}");
    var labels = peer.labels().toBuilder().put("Protocol", "Paxos");
    var slots = labels.put("Queue", "Slots").build();
    var recovery = labels.put("Queue", "Recovery").build();

    return register(
        peer,
        () -> {
          var status = view.get();
          depth.record(status.slots().packets(), slots);
          depth.record(status.recovery().packets(), recovery);
        },
        depth);
  }

  private synchronized BatchCallback register(
      Peer peer, Runnable collect, ObservableMeasurement first, ObservableMeasurement... rest) {
    if (active.contains(peer)) {
      throw new IllegalStateException("Peer alias in use");
    }

    var callback = meter.batchCallback(collect, first, rest);
    active.add(peer);

    return new BatchCallback() {
      private boolean closed;

      @Override
      public synchronized void close() {
        if (!closed) {
          callback.close();
          release(peer);
          closed = true;
        }
      }
    };
  }

  private synchronized void release(Peer peer) {
    active.remove(peer);
  }

  // The bridge copies all 64 bits. The chart accepts signed values.
  private static long fit(long value) {
    return value < 0 ? Long.MAX_VALUE : value;
  }

  static long applyLag(long committed, long applied) {
    return Long.compareUnsigned(committed, applied) < 0 ? 0 : fit(committed - applied);
  }

  /// Trace one attempt in the caller's current context. Use a fixed name such as `registry.charge`.
  /// Leave request contents, results and exception messages out of the trace.
  <T> T trace(String operation, Call<T> call) throws InterruptedException {
    var span = tracer.spanBuilder(operation).startSpan();
    try (var scope = span.makeCurrent()) {
      return call.run();
    } catch (InterruptedException | RuntimeException failure) {
      // A failed wait can still leave a committed fee. Pass the original exception to the caller.
      span.setAttribute("error.type", failure.getClass().getName());
      span.setStatus(StatusCode.ERROR);
      throw failure;
    } finally {
      span.end();
    }
  }

  /// Wrap the endpoint once to see all exchanges made by a session, including renewals and close.
  Coordination.Endpoint traceExchanges(Coordination.Endpoint endpoint) {
    return (request, timeout) ->
        trace("quorumkit.coordination.exchange", () -> endpoint.exchange(request, timeout));
  }
}
