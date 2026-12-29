package org.quorumkit.registry;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertThrowsExactly;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.io.IOException;
import java.time.Duration;
import java.util.List;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.Executors;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.TimeoutException;
import java.util.concurrent.atomic.AtomicLong;
import java.util.concurrent.atomic.AtomicReference;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.Timeout;
import org.quorumkit.abd.Abd;
import org.quorumkit.abd.Store;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.paxos.Journal;
import org.quorumkit.paxos.Paxos;
import org.quorumkit.raft.Raft;
import org.quorumkit.registry.Cashiers.ChargeUnknownException;
import org.quorumkit.registry.Cashiers.InterruptedChargeException;
import org.quorumkit.registry.Checkout.Book;
import org.quorumkit.registry.Checkout.Deadline;
import org.quorumkit.registry.Checkout.Ticket;
import org.quorumkit.registry.Till.Receipt;
import org.quorumkit.registry.Till.Refusal;
import org.quorumkit.registry.Till.Request;
import org.quorumkit.registry.Till.Result;

@NullMarked
@Timeout(20)
class CheckoutTest {
  private static final Duration WAIT = Duration.ofSeconds(5);
  private static final Request ALICE = new Request("Alice", 7, "Steve");
  private static final Receipt FIRST = new Receipt(ALICE, 99);

  @Test
  void switchOneProviderAtATime() throws Exception {
    var network = new RegistryNetwork();
    var names = StateMachine.returningNewState("Gale", Codec.utf8(), (old, name) -> name);
    var printer = new ReceiptPrinter();
    try (var sign =
            Abd.singleWriter("sign", 1, 0)
                .createClient(0, Store.inMemory(), "Steve", Codec.utf8(), network);
        var fees =
            Paxos.majority("fees", 1).createClient(0, Journal.memory(), Till.machine(), network);
        var south = Raft.inMemory("south").open(Till.machine());
        var otherSign = Raft.inMemory("other").open(names)) {
      var north = new Checkout(sign::read, Cashiers.fees(fees), printer::printOnce);
      var copies = new Checkout(sign::read, Cashiers.fees(south), printer::printOnce);
      var other = new Checkout(Cashiers.sign(otherSign), Cashiers.fees(south), printer::printOnce);

      var ticket = new Ticket("fees", "Alice", 7);
      assertThrows(
          IllegalArgumentException.class, () -> copies.place(ticket, Deadline.after(WAIT)));
      assertTrue(ticket.request().isEmpty());
      // Both desks see the same board. Only the north office has captured Steve.
      var saved = north.capture(ticket, Deadline.after(WAIT));
      sign.write("Shirley");
      var back = new Ticket(ticket.group(), saved);
      assertEquals(FIRST, north.place(back, Deadline.after(WAIT)));
      assertEquals(
          Refusal.NUMBER_IN_USE, north.place(new Ticket("fees", "Alice", 7), Deadline.after(WAIT)));

      var secondTicket = new Ticket("south", "Alice", 7);
      var second = new Receipt(new Request("Alice", 7, "Shirley"), 99);
      assertEquals(second, copies.place(secondTicket, Deadline.after(WAIT)));
      otherSign.submit("Glen");
      var third = new Receipt(new Request("Bob", 7, "Glen"), 98);
      assertEquals(third, other.place(new Ticket("south", "Bob", 7), Deadline.after(WAIT)));
      assertEquals(List.of(FIRST, second, third), printer.tray());
      assertEquals(99, fees.readWithQuorum().balance());
      assertEquals(98, south.readWithQuorum().balance());
    }
  }

  @Test
  void chargeEachStepToOneClock() throws Exception {
    var now = new AtomicLong();
    var deadline = new Deadline(now::get, 100);
    var ticket = new Ticket("fees", "Alice", 7);
    var printer = new ReceiptPrinter();
    var checkout =
        new Checkout(
            time -> {
              assertEquals(Duration.ofNanos(100), time);
              now.addAndGet(35);
              return "Steve";
            },
            new Book(
                "fees",
                (request, time) -> {
                  assertEquals(ALICE, request);
                  assertEquals(Duration.ofNanos(65), time);
                  now.addAndGet(65);
                  return FIRST;
                }),
            printer::printOnce);

    assertThrows(TimeoutException.class, () -> checkout.place(ticket, deadline));
    assertEquals(FIRST, ticket.result().orElseThrow());
    assertTrue(printer.tray().isEmpty());
    assertEquals(FIRST, checkout.place(ticket, Deadline.after(WAIT)));
    assertEquals(List.of(FIRST), printer.tray());
  }

  @Test
  void thePrinterCanLoseItsReply() throws Exception {
    var printer = new ReceiptPrinter();
    var ticket = new Ticket("fees", "Alice", 7);
    try (var fees = Raft.inMemory("fees").open(Till.machine())) {
      var book = Cashiers.fees(fees);
      var jam =
          new Checkout(
              time -> "Steve",
              book,
              (group, receipt, time) -> {
                printer.printOnce(group, receipt, time);
                throw new IOException("Printer unplugged");
              });
      assertThrows(IOException.class, () -> jam.place(ticket, Deadline.after(WAIT)));
      assertEquals(FIRST, ticket.result().orElseThrow());
      long charged = fees.status().lastIndex();

      var checkout = new Checkout(time -> "Shirley", book, printer::printOnce);
      assertEquals(FIRST, checkout.place(ticket, Deadline.after(WAIT)));
      assertEquals(charged, fees.status().lastIndex());
      var restarted = new Ticket(ticket.group(), ticket.request().orElseThrow());
      assertEquals(FIRST, checkout.place(restarted, Deadline.after(WAIT)));
      assertEquals(List.of(FIRST), printer.tray());
      assertEquals(99, fees.readWithQuorum().balance());
    }
  }

  @Test
  void refuseSomeoneElsesReceipt() {
    var printer = new ReceiptPrinter();
    var book = new Book("fees", (request, time) -> FIRST);
    var checkout = new Checkout(time -> "Steve", book, printer::printOnce);
    var ticket = new Ticket("fees", "Bob", 7);
    assertThrows(IOException.class, () -> checkout.place(ticket, Deadline.after(WAIT)));
    assertTrue(ticket.result().isEmpty());
    assertTrue(printer.tray().isEmpty());
  }

  // Pause after admission and let the applicant leave. The next desk must find the same receipt
  // even if the board has changed in the meantime.
  private static final class SlowTill {
    final CountDownLatch applying = new CountDownLatch(1);
    final CountDownLatch resume = new CountDownLatch(1);

    StateMachine<Till, Request, Result> machine() {
      var till = Till.machine();
      return StateMachine.returningCustomResult(
          till.initialState(),
          till.commands(),
          (state, request) -> {
            applying.countDown();
            try {
              assertTrue(resume.await(5, TimeUnit.SECONDS));
            } catch (InterruptedException interrupted) {
              Thread.currentThread().interrupt();
              throw new AssertionError(interrupted);
            }
            return till.apply(state, request);
          });
    }
  }

  @FunctionalInterface
  private interface Trial {
    void run(SlowTill till, Book book) throws Exception;
  }

  private static void bothCashiers(Trial trial) throws Exception {
    var first = new SlowTill();
    try (var fees = Raft.inMemory("fees").open(first.machine())) {
      trial.run(first, Cashiers.fees(fees));
    }

    var second = new SlowTill();
    var groupSpec = Paxos.majority("fees", 1);
    try (var fees =
        groupSpec.createClient(0, Journal.memory(), second.machine(), new RegistryNetwork())) {
      trial.run(second, Cashiers.fees(fees));
    }
  }

  @Test
  void timeoutOnEitherSideOfAdmission() throws Exception {
    bothCashiers((till, book) -> {
      var ticket = new Ticket("fees", "Alice", 7);
      var sign = new AtomicReference<>("Steve");
      var printer = new ReceiptPrinter();
      var checkout = new Checkout(time -> sign.get(), book, printer::printOnce);
      assertThrows(
          TimeoutException.class, () -> checkout.place(ticket, Deadline.after(Duration.ZERO)));
      assertTrue(ticket.request().isEmpty());

      try {
        var deadline = Deadline.after(Duration.ofMillis(250));
        assertThrows(ChargeUnknownException.class, () -> checkout.place(ticket, deadline));
        assertEquals(0, till.applying.getCount());
        assertTrue(ticket.result().isEmpty());
        assertTrue(printer.tray().isEmpty());
      } finally {
        till.resume.countDown();
      }

      sign.set("Shirley");
      assertEquals(FIRST, checkout.place(ticket, Deadline.after(WAIT)));
      assertEquals(List.of(FIRST), printer.tray());
    });
  }

  @Test
  void leaveDuringApplicationAndKeepTheOriginalRequest() throws Exception {
    bothCashiers((till, book) -> {
      var printer = new ReceiptPrinter();
      var checkout = new Checkout(time -> "Steve", book, printer::printOnce);
      var ticket = new Ticket("fees", "Alice", 7);
      var caller = new CompletableFuture<Thread>();
      try (var callers = Executors.newVirtualThreadPerTaskExecutor()) {
        var charge =
            callers.submit(() -> {
              caller.complete(Thread.currentThread());
              assertThrowsExactly(
                  InterruptedChargeException.class,
                  () -> checkout.place(ticket, Deadline.after(WAIT)));
              return Thread.currentThread().isInterrupted();
            });

        try {
          assertTrue(till.applying.await(3, TimeUnit.SECONDS));
          caller.get().interrupt();
          assertTrue(charge.get());
          assertTrue(printer.tray().isEmpty());
        } finally {
          till.resume.countDown();
        }
      }

      var saved = ticket.request().orElseThrow();
      assertEquals(ALICE, saved);
      assertEquals(FIRST, checkout.place(new Ticket(ticket.group(), saved), Deadline.after(WAIT)));
      assertEquals(List.of(FIRST), printer.tray());
    });
  }
}
