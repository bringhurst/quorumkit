package org.quorumkit.shop;

import io.opentelemetry.api.OpenTelemetry;
import io.opentelemetry.api.common.Attributes;
import io.opentelemetry.api.metrics.BatchCallback;
import io.opentelemetry.api.metrics.Meter;
import io.opentelemetry.api.trace.StatusCode;
import io.opentelemetry.api.trace.Tracer;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.coordination.Coordination;
import org.quorumkit.raft.Replica;
import org.quorumkit.raft.Status;

/// How long did Ada wait for a receipt? A follower can apply the same order tomorrow during
/// recovery. Time the call on Ada's thread. Let the metrics reader sample each peer separately.
@NullMarked
final class ShopTelemetry {
  @FunctionalInterface
  interface Call<T> {
    T run() throws InterruptedException;
  }

  private final Meter meter;
  private final Tracer tracer;

  ShopTelemetry(OpenTelemetry telemetry) {
    meter = telemetry.getMeter("org.quorumkit.shop");
    tracer = telemetry.getTracer("org.quorumkit.shop");
  }

  /// Register one callback per replica. Give each peer a stable label and close the callback before
  /// closing the replica. The application owns the SDK and chooses its exporters.
  BatchCallback observe(Replica<?, ?, ?> replica, Attributes labels) {
    var term = meter.gaugeBuilder("quorumkit.replica.term").ofLongs().buildObserver();
    var leader = meter.gaugeBuilder("quorumkit.replica.is_leader").ofLongs().buildObserver();
    var lag = meter.gaugeBuilder("quorumkit.replica.apply_lag").ofLongs().buildObserver();
    var snapshot = meter.gaugeBuilder("quorumkit.replica.snapshot_index").ofLongs().buildObserver();

    return meter.batchCallback(
        () -> {
          // Two status calls could straddle an election. Read one immutable view for all gauges.
          Status status;
          try {
            status = replica.status();
          } catch (IllegalStateException closed) {
            // A collection already in progress can race with shutdown. Skip this sample.
            return;
          }

          term.record(status.term(), labels);
          leader.record(status.role() == Status.Role.LEADER ? 1 : 0, labels);
          lag.record(status.commitIndex() - status.appliedIndex(), labels);
          snapshot.record(status.snapshotIndex(), labels);
        },
        term,
        leader,
        lag,
        snapshot);
  }

  /// Trace one attempt in the caller's current context. Use a fixed name such as `shop.sell`. Leave
  /// order contents, results and exception messages out of the trace.
  <T> T trace(String operation, Call<T> call) throws InterruptedException {
    var span = tracer.spanBuilder(operation).startSpan();
    try (var scope = span.makeCurrent()) {
      return call.run();
    } catch (InterruptedException | RuntimeException failure) {
      // A failed wait can still leave a committed order. Pass the original exception to the caller.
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
