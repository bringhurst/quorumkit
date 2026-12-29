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
import org.quorumkit.registry.Till.Receipt;
import org.quorumkit.registry.Till.Request;
import org.quorumkit.registry.Till.Result;

/// The printer timed out after a second. How much of that second went to the till? Expect one
/// charge, three attempts to reach B and two votes on disk. See Paxos Made Simple, section 2.5.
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
      // Open the book and prepare the ballot before Alice arrives.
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

  private byte[] offer(Step<Request, Result> step, int to, boolean queued) {
    assertEquals(1, step.outgoing().size());
    var packet = step.outgoing().getFirst();
    assertEquals(to, packet.to());

    var bytes = packet.bytes();
    batch.packet(bytes.length, queued);
    return bytes;
  }

  private Result submit(
      Replica<Till, Request, Result> a, Replica<Till, Request, Result> b, Request request)
      throws IOException {
    var charge = a.submit(request);
    // Lose the first request and the next reply. B still has its vote on the third try.
    var first = offer(charge, 1, /* queued= */ false);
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
    assertEquals(charge.submittedSlot(), applied.slot());
    assertEquals(request, applied.command());
    assertEquals(List.of(applied), heard.applied());
    return applied.result();
  }

  @Test
  void thePrinterMissedTheDeadlineAfterTheCharge() throws Exception {
    var group = Paxos.majority("till", 2);
    var metrics = new CheckoutMetrics(telemetry.getOpenTelemetry(), () -> now);
    var printer = new ReceiptPrinter();
    // The two five-byte names, two lengths, version and eight-byte number take 21 bytes.
    var ticket = new Ticket("till", new Request("Alice", 7, "Steve"));
    var receipt = new Receipt(ticket.request().orElseThrow(), 99);

    try (var a = group.create(0, new Notebook(), Till.machine());
        var b = group.create(1, new Notebook(), Till.machine())) {
      var promise = b.receive(0, a.prepare().outgoing().getFirst().bytes());
      assertTrue(a.receive(1, promise.outgoing().getFirst().bytes()).outgoing().isEmpty());

      var book =
          metrics.paxosFees(new Book(group.group(), (request, time) -> submit(a, b, request)));
      var checkout =
          new Checkout(
              time -> "Gale",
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
