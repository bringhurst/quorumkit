package org.quorumkit.registry;

import io.opentelemetry.api.OpenTelemetry;
import io.opentelemetry.api.common.AttributeKey;
import io.opentelemetry.api.common.Attributes;
import io.opentelemetry.api.metrics.DoubleHistogram;
import io.opentelemetry.api.metrics.LongCounter;
import java.io.IOException;
import java.time.Duration;
import java.util.concurrent.RejectedExecutionException;
import java.util.concurrent.TimeoutException;
import java.util.function.LongSupplier;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.abd.InterruptedWriteException;
import org.quorumkit.abd.WriteReceipt;
import org.quorumkit.abd.WriteUnknownException;
import org.quorumkit.paxos.LimitException;
import org.quorumkit.raft.Operations;
import org.quorumkit.raft.RejectedException;
import org.quorumkit.registry.Cashiers.ChargeUnknownException;
import org.quorumkit.registry.Cashiers.InterruptedChargeException;
import org.quorumkit.registry.Checkout.Book;
import org.quorumkit.registry.Checkout.Sign;
import org.quorumkit.registry.Till.Request;
import org.quorumkit.registry.Till.Result;

/// Alice tries twice for one certified copy. How many calls should appear on the chart? Count both
/// attempts. Only the fee book knows how many times it charged the fund.
@NullMarked
final class CheckoutMetrics {
  @FunctionalInterface
  private interface Call<T> {
    T run() throws InterruptedException, TimeoutException, IOException;
  }

  private static final AttributeKey<String> PROTOCOL = AttributeKey.stringKey("Protocol");
  private static final AttributeKey<String> OPERATION = AttributeKey.stringKey("Operation");
  private static final AttributeKey<String> OUTCOME = AttributeKey.stringKey("Outcome");

  private final LongCounter calls;
  private final DoubleHistogram duration;
  private final LongSupplier clock;

  CheckoutMetrics(OpenTelemetry telemetry) {
    this(telemetry, System::nanoTime);
  }

  CheckoutMetrics(OpenTelemetry telemetry, LongSupplier clock) {
    var meter = telemetry.getMeter("org.quorumkit.registry");
    calls = meter.counterBuilder("ExampleApplication.QuorumKit.Calls").setUnit("{call}").build();
    duration =
        meter.histogramBuilder("ExampleApplication.QuorumKit.CallDuration").setUnit("s").build();
    this.clock = clock;
  }

  WriteReceipt write(org.quorumkit.abd.Client<String> peer, String name, Duration time)
      throws InterruptedException, TimeoutException, IOException {
    return measure("ABD", "Write", () -> peer.write(name, time));
  }

  Sign sign(org.quorumkit.abd.Client<String> peer) {
    return time -> measure("ABD", "Read", () -> peer.read(time));
  }

  Sign sign(Operations<String, String, String> peer) {
    var sign = Cashiers.sign(peer);
    return time -> measure("Raft", "Read", () -> sign.read(time));
  }

  int balance(Operations<Till, Request, Result> peer, Duration time)
      throws InterruptedException, TimeoutException, IOException {
    return measure("Raft", "Read", () -> Cashiers.read(peer, time).balance());
  }

  int balance(org.quorumkit.paxos.Client<Till, Request, Result> peer, Duration time)
      throws InterruptedException, TimeoutException, IOException {
    return measure("Paxos", "Read", () -> peer.readWithQuorum(time).balance());
  }

  /// Use the same call boundary for a host that drives the two voters itself.
  Book paxosFees(Book book) {
    return fees("Paxos", book);
  }

  Book fees(org.quorumkit.paxos.Client<Till, Request, Result> peer) {
    return paxosFees(Cashiers.fees(peer));
  }

  Book fees(Operations<Till, Request, Result> peer) {
    return fees("Raft", Cashiers.fees(peer));
  }

  private Book fees(String protocol, Book book) {
    return new Book(
        book.group(),
        (request, time) -> measure(protocol, "Submit", () -> book.submit(request, time)));
  }

  private <T> T measure(String protocol, String operation, Call<T> call)
      throws InterruptedException, TimeoutException, IOException {
    long start = clock.getAsLong();
    T answer;
    try {
      answer = call.run();
    } catch (InterruptedException | TimeoutException | IOException | RuntimeException failure) {
      record(start, protocol, operation, outcome(failure));
      throw failure;
    }

    record(start, protocol, operation, "Success");
    return answer;
  }

  // An interruption after admission can leave the fund a dollar short. Classify that interruption
  // before looking at the general case. The caller gets the original exception and interrupt flag.
  private static String outcome(Exception failure) {
    return switch (failure) {
      case InterruptedWriteException ignored -> "Unknown";
      case WriteUnknownException ignored -> "Unknown";
      case InterruptedChargeException ignored -> "Unknown";
      case ChargeUnknownException ignored -> "Unknown";
      case InterruptedException ignored -> "Interrupted";
      case TimeoutException ignored -> "Timeout";
      case RejectedExecutionException ignored -> "Refused";
      case RejectedException ignored -> "Refused";
      case LimitException ignored -> "Refused";
      default -> "Failed";
    };
  }

  private void record(long start, String protocol, String operation, String outcome) {
    long elapsed = clock.getAsLong() - start;
    var labels = Attributes.of(PROTOCOL, protocol, OPERATION, operation, OUTCOME, outcome);
    calls.add(1, labels);
    duration.record(elapsed / 1_000_000_000.0, labels);
  }
}
