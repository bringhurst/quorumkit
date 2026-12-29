package org.quorumkit.registry;

import java.io.IOException;
import java.time.Duration;
import java.util.Optional;
import java.util.concurrent.TimeoutException;
import java.util.function.LongSupplier;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.registry.Till.Order;
import org.quorumkit.registry.Till.Receipt;
import org.quorumkit.registry.Till.Result;

/// Ada reads Steve. The sign changes to Shirley while she waits for a receipt. What name should go
/// on her retry? Keep the first spelling on her ticket. Give the sign, till and printer the time
/// left on the same clock.
@NullMarked
public record Checkout(Sign sign, Book orders, Printer printer) {
  /// Read the name once when the customer opens a ticket.
  @FunctionalInterface
  public interface Sign {
    String read(Duration time) throws InterruptedException, TimeoutException, IOException;
  }

  /// Wait for the till to apply the order before returning its answer.
  @FunctionalInterface
  public interface Submit {
    Result submit(Order order, Duration time)
        throws InterruptedException, TimeoutException, IOException;
  }

  /// Bind the cashier to the group that owns this customer's order number.
  public record Book(String group, Submit cashier) {
    Result submit(Order order, Duration time)
        throws InterruptedException, TimeoutException, IOException {
      return cashier.submit(order, time);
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
        throw new InterruptedException("Customer left the line");
      }

      long left = end - clock.getAsLong();
      if (left <= 0) {
        throw new TimeoutException("Checkout deadline passed");
      }
      return Duration.ofNanos(left);
    }
  }

  /// One customer owns this ticket and makes one attempt at a time. Save the group and captured
  /// order before submitting if a different process may need to finish the sale.
  @NullMarked
  public static final class Ticket {
    private final String group;
    private final String customer;
    private final long number;
    private Optional<Order> order = Optional.empty();
    private Optional<Result> result = Optional.empty();

    public Ticket(String group, String customer, long number) {
      this.group = group;
      this.customer = customer;
      this.number = number;
    }

    public Ticket(String group, Order saved) {
      this(group, saved.customer(), saved.number());
      order = Optional.of(saved);
    }

    public String group() {
      return group;
    }

    public Optional<Order> order() {
      return order;
    }

    public Optional<Result> result() {
      return result;
    }
  }

  public Order capture(Ticket ticket, Deadline deadline)
      throws InterruptedException, TimeoutException, IOException {
    if (!orders.group().equals(ticket.group)) {
      throw new IllegalArgumentException("Ticket belongs to another till");
    }

    if (ticket.order.isEmpty()) {
      var name = sign.read(deadline.remaining());
      ticket.order = Optional.of(new Order(ticket.customer, ticket.number, name));
    }
    return ticket.order.orElseThrow();
  }

  public Result place(Ticket ticket, Deadline deadline)
      throws InterruptedException, TimeoutException, IOException {
    var order = capture(ticket, deadline);
    if (ticket.result.isEmpty()) {
      var result = orders.submit(order, deadline.remaining());
      if (result instanceof Receipt receipt && !receipt.order().equals(order)) {
        throw new IOException("Receipt for a different order");
      }
      ticket.result = Optional.of(result);
    }

    // A jammed printer leaves the customer with a sale and a reason to retry just the print.
    var answer = ticket.result.orElseThrow();
    if (answer instanceof Receipt receipt) {
      printer.printOnce(ticket.group, receipt, deadline.remaining());
    }
    return answer;
  }
}
