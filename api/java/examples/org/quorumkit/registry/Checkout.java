package org.quorumkit.registry;

import java.io.IOException;
import java.time.Duration;
import java.util.Optional;
import java.util.concurrent.TimeoutException;
import java.util.function.LongSupplier;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.registry.Till.Receipt;
import org.quorumkit.registry.Till.Request;
import org.quorumkit.registry.Till.Result;

/// Alice asks for a certified copy. The board changes from Steve to Shirley before the fee goes
/// through. Which spelling reaches the printer? Capture the name once on her ticket and give each
/// step the time left on the same clock.
@NullMarked
public record Checkout(Sign sign, Book fees, Printer printer) {
  /// Read the name once when the applicant opens a ticket.
  @FunctionalInterface
  public interface Sign {
    String read(Duration time) throws InterruptedException, TimeoutException, IOException;
  }

  /// Wait for the till to apply the request before returning its answer.
  @FunctionalInterface
  public interface Submit {
    Result submit(Request request, Duration time)
        throws InterruptedException, TimeoutException, IOException;
  }

  /// Bind the cashier to the group that owns this applicant's request number.
  public record Book(String group, Submit cashier) {
    Result submit(Request request, Duration time)
        throws InterruptedException, TimeoutException, IOException {
      return cashier.submit(request, time);
    }
  }

  /// A retry can bring the same receipt back to this printer.
  @FunctionalInterface
  public interface Printer {
    void printOnce(String group, Receipt receipt, Duration time)
        throws InterruptedException, TimeoutException, IOException;
  }

  /// Every step spends time from one deadline on the same monotonic nanosecond clock.
  public record Deadline(LongSupplier clock, long end) {
    public static Deadline after(Duration time) {
      if (!time.isPositive()) {
        return new Deadline(System::nanoTime, System.nanoTime());
      }
      return new Deadline(System::nanoTime, System.nanoTime() + time.toNanos());
    }

    Duration remaining() throws InterruptedException, TimeoutException {
      if (Thread.currentThread().isInterrupted()) {
        throw new InterruptedException("Caller stopped waiting");
      }

      long left = end - clock.getAsLong();
      if (left <= 0) {
        throw new TimeoutException("Checkout deadline passed");
      }
      return Duration.ofNanos(left);
    }
  }

  /// One applicant owns this ticket and makes one attempt at a time. Save the group and captured
  /// request before submitting if a different process may need to finish the request.
  @NullMarked
  public static final class Ticket {
    private final String group;
    private final String applicant;
    private final long number;
    private Optional<Request> request = Optional.empty();
    private Optional<Result> result = Optional.empty();

    public Ticket(String group, String applicant, long number) {
      this.group = group;
      this.applicant = applicant;
      this.number = number;
    }

    public Ticket(String group, Request saved) {
      this(group, saved.applicant(), saved.number());
      request = Optional.of(saved);
    }

    public String group() {
      return group;
    }

    public Optional<Request> request() {
      return request;
    }

    public Optional<Result> result() {
      return result;
    }
  }

  public Request capture(Ticket ticket, Deadline deadline)
      throws InterruptedException, TimeoutException, IOException {
    if (!fees.group().equals(ticket.group)) {
      throw new IllegalArgumentException("Ticket belongs to another till");
    }

    // A retry must never read a later spelling into an old request.
    if (ticket.request.isEmpty()) {
      var name = sign.read(deadline.remaining());
      ticket.request = Optional.of(new Request(ticket.applicant, ticket.number, name));
    }
    return ticket.request.orElseThrow();
  }

  public Result place(Ticket ticket, Deadline deadline)
      throws InterruptedException, TimeoutException, IOException {
    var request = capture(ticket, deadline);
    if (ticket.result.isEmpty()) {
      var result = fees.submit(request, deadline.remaining());
      if (result instanceof Receipt receipt && !receipt.request().equals(request)) {
        throw new IOException("Receipt for a different request");
      }
      ticket.result = Optional.of(result);
    }

    // If the printer jams, the ticket already has the receipt. Retry just the print.
    var answer = ticket.result.orElseThrow();
    if (answer instanceof Receipt receipt) {
      printer.printOnce(ticket.group, receipt, deadline.remaining());
    }
    return answer;
  }
}
