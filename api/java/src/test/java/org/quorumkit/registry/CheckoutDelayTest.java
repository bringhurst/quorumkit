package org.quorumkit.registry;

import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import io.opentelemetry.sdk.testing.junit5.OpenTelemetryExtension;
import java.io.IOException;
import java.time.Duration;
import java.util.List;
import java.util.Optional;
import java.util.concurrent.TimeoutException;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.extension.RegisterExtension;
import org.quorumkit.paxos.Journal;
import org.quorumkit.paxos.Paxos;
import org.quorumkit.paxos.Replica;
import org.quorumkit.paxos.Step;
import org.quorumkit.registry.Checkout.Book;
import org.quorumkit.registry.Checkout.Deadline;
import org.quorumkit.registry.Checkout.Ticket;
import org.quorumkit.registry.Till.Order;
import org.quorumkit.registry.Till.Receipt;
import org.quorumkit.registry.Till.Result;

/// The printer timed out after a second. How much of that second went to the till? Expect one sale,
/// three attempts to reach B and two votes on disk. See Paxos Made Simple, section 2.5.
@NullMarked
class CheckoutDelayTest {
  @RegisterExtension
  static final OpenTelemetryExtension telemetry = OpenTelemetryExtension.create();

  private long now;
  private final HostMetrics.Batch batch =
      new HostMetrics.Batch(HostMetrics.Protocol.PAXOS, () -> now);

  private final class Notebook implements Journal.Storage {
    private final Journal.Storage disk = Journal.memory();

    @Override
    public Optional<Journal.Contents> load() throws IOException {
      return disk.load();
    }

    @Override
    public void save(Journal.Cursor next, byte[] data) throws IOException {
      // Open the book and prepare the ballot before Ada arrives.
      if (next.sequence() <= 2) {
        disk.save(next, data);
        return;
      }

      batch.save(
          data.length,
          () -> {
            now += 125_000_000;
            disk.save(next, data);
          });
    }
  }

  private byte[] offer(Step<Order, Result> step, int to, boolean queued) {
    assertEquals(1, step.outgoing().size());
    var packet = step.outgoing().getFirst();
    assertEquals(to, packet.to());

    var bytes = packet.bytes();
    batch.packet(bytes.length, queued);
    return bytes;
  }

  private Result submit(Replica<Till, Order, Result> a, Replica<Till, Order, Result> b, Order order)
      throws IOException {
    var sale = a.submit(order);
    var first = offer(sale, 1, /* queued= */ false);
    now += 250_000_000;

    var second = offer(a.retry(), 1, /* queued= */ true);
    assertArrayEquals(first, second);
    var lost = offer(b.receive(0, second), 0, /* queued= */ false);
    now += 250_000_000;

    var third = offer(a.retry(), 1, /* queued= */ true);
    assertArrayEquals(first, third);
    var vote = offer(b.receive(0, third), 0, /* queued= */ true);
    assertArrayEquals(lost, vote);

    var decision = a.receive(1, vote);
    var heard = b.receive(0, offer(decision, 1, /* queued= */ true));
    assertTrue(a.receive(1, offer(heard, 0, /* queued= */ true)).outgoing().isEmpty());

    var applied = decision.applied().getFirst();
    assertEquals(sale.submittedSlot(), applied.slot());
    assertEquals(order, applied.command());
    assertEquals(List.of(applied), heard.applied());
    return applied.result();
  }

  @Test
  void thePrinterMissedTheDeadlineAfterTheSale() throws Exception {
    var group = Paxos.majority("till", 2);
    var metrics = new CheckoutMetrics(telemetry.getOpenTelemetry(), () -> now);
    var printer = new ReceiptPrinter();
    var ticket = new Ticket("till", new Order("Ada", 7, "Steve"));
    var receipt = new Receipt(ticket.order().orElseThrow(), 99);

    try (var a = group.create(0, new Notebook(), Till.machine());
        var b = group.create(1, new Notebook(), Till.machine())) {
      var promise = b.receive(0, a.prepare().outgoing().getFirst().bytes());
      assertTrue(a.receive(1, promise.outgoing().getFirst().bytes()).outgoing().isEmpty());

      var book = metrics.paxosOrders(new Book(group.group(), (order, time) -> submit(a, b, order)));
      var checkout =
          new Checkout(
              time -> "Moon",
              book,
              (name, answer, time) -> {
                assertEquals(Duration.ofMillis(250), time);
                printer.printOnce(name, answer, time);
                now += time.toNanos();
                throw new TimeoutException("No reply from printer");
              });

      var deadline = new Deadline(() -> now, 1_000_000_000);
      assertThrows(TimeoutException.class, () -> checkout.place(ticket, deadline));
      assertEquals(1_000_000_000, now);
      assertEquals(receipt, ticket.result().orElseThrow());

      var retry = new Checkout(checkout.sign(), book, printer::printOnce);
      assertEquals(receipt, retry.place(ticket, new Deadline(() -> now, 2_000_000_000)));
      assertEquals(List.of(receipt), printer.tray());
      assertEquals(99, a.readLocal().balance());
      assertEquals(99, b.readLocal().balance());
    }

    new HostMetrics(telemetry.getOpenTelemetry()).record(batch);
    MetricReader.check(telemetry.getMetrics(), "/slow.txt");
  }
}
