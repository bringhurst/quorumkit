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
import org.quorumkit.registry.Cashiers.InterruptedSaleException;
import org.quorumkit.registry.Cashiers.SaleUnknownException;
import org.quorumkit.registry.Checkout.Book;
import org.quorumkit.registry.Checkout.Deadline;
import org.quorumkit.registry.Checkout.Ticket;
import org.quorumkit.registry.Till.Order;
import org.quorumkit.registry.Till.Receipt;
import org.quorumkit.registry.Till.Refusal;
import org.quorumkit.registry.Till.Result;

@NullMarked
@Timeout(20)
class CheckoutTest {
  private static final Duration WAIT = Duration.ofSeconds(5);
  private static final Order ADA = new Order("Ada", 7, "Steve");
  private static final Receipt FIRST = new Receipt(ADA, 99);

  @Test
  void switchOneProviderAtATime() throws Exception {
    var network = new RegistryNetwork();
    var names = StateMachine.returningNewState("Moon", Codec.utf8(), (old, name) -> name);
    var printer = new ReceiptPrinter();
    try (var sign =
            Abd.singleWriter("sign", 1, 0)
                .createClient(0, Store.inMemory(), "Steve", Codec.utf8(), network);
        var orders =
            Paxos.majority("orders", 1).createClient(0, Journal.memory(), Till.machine(), network);
        var returns = Raft.inMemory("returns").open(Till.machine());
        var otherSign = Raft.inMemory("other").open(names)) {
      var sales = new Checkout(sign::read, Cashiers.orders(orders), printer::printOnce);
      var copies = new Checkout(sign::read, Cashiers.orders(returns), printer::printOnce);
      var other =
          new Checkout(Cashiers.sign(otherSign), Cashiers.orders(returns), printer::printOnce);

      var ticket = new Ticket("orders", "Ada", 7);
      assertThrows(
          IllegalArgumentException.class, () -> copies.place(ticket, Deadline.after(WAIT)));
      assertTrue(ticket.order().isEmpty());
      var saved = sales.capture(ticket, Deadline.after(WAIT));
      sign.write("Shirley");
      var back = new Ticket(ticket.group(), saved);
      assertEquals(FIRST, sales.place(back, Deadline.after(WAIT)));
      assertEquals(
          Refusal.NUMBER_IN_USE, sales.place(new Ticket("orders", "Ada", 7), Deadline.after(WAIT)));

      var refund = new Ticket("returns", "Ada", 7);
      var second = new Receipt(new Order("Ada", 7, "Shirley"), 99);
      assertEquals(second, copies.place(refund, Deadline.after(WAIT)));
      otherSign.submit("Star");
      var third = new Receipt(new Order("Bo", 7, "Star"), 98);
      assertEquals(third, other.place(new Ticket("returns", "Bo", 7), Deadline.after(WAIT)));
      assertEquals(List.of(FIRST, second, third), printer.tray());
      assertEquals(99, orders.readWithQuorum().balance());
      assertEquals(98, returns.readWithQuorum().balance());
    }
  }

  @Test
  void chargeEachStepToOneClock() throws Exception {
    var now = new AtomicLong();
    var deadline = new Deadline(now::get, 100);
    var ticket = new Ticket("orders", "Ada", 7);
    var printer = new ReceiptPrinter();
    var checkout =
        new Checkout(
            time -> {
              assertEquals(Duration.ofNanos(100), time);
              now.addAndGet(35);
              return "Steve";
            },
            new Book(
                "orders",
                (order, time) -> {
                  assertEquals(ADA, order);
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
    var ticket = new Ticket("orders", "Ada", 7);
    try (var orders = Raft.inMemory("orders").open(Till.machine())) {
      var book = Cashiers.orders(orders);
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
      long sold = orders.status().lastIndex();

      var checkout = new Checkout(time -> "Shirley", book, printer::printOnce);
      assertEquals(FIRST, checkout.place(ticket, Deadline.after(WAIT)));
      assertEquals(sold, orders.status().lastIndex());
      var restarted = new Ticket(ticket.group(), ticket.order().orElseThrow());
      assertEquals(FIRST, checkout.place(restarted, Deadline.after(WAIT)));
      assertEquals(List.of(FIRST), printer.tray());
      assertEquals(99, orders.readWithQuorum().balance());
    }
  }

  @Test
  void refuseSomeoneElsesReceipt() {
    var printer = new ReceiptPrinter();
    var book = new Book("orders", (order, time) -> FIRST);
    var checkout = new Checkout(time -> "Steve", book, printer::printOnce);
    var ticket = new Ticket("orders", "Bo", 7);
    assertThrows(IOException.class, () -> checkout.place(ticket, Deadline.after(WAIT)));
    assertTrue(ticket.result().isEmpty());
    assertTrue(printer.tray().isEmpty());
  }

  // Hold an admitted sale until the customer leaves. A second cashier has to find the receipt
  // even if the shop has changed the sign in the meantime.
  private static final class SlowTill {
    final CountDownLatch applying = new CountDownLatch(1);
    final CountDownLatch resume = new CountDownLatch(1);

    StateMachine<Till, Order, Result> machine() {
      var till = Till.machine();
      return StateMachine.returningCustomResult(
          till.initialState(),
          till.commands(),
          (state, order) -> {
            applying.countDown();
            try {
              assertTrue(resume.await(5, TimeUnit.SECONDS));
            } catch (InterruptedException interrupted) {
              Thread.currentThread().interrupt();
              throw new AssertionError(interrupted);
            }
            return till.apply(state, order);
          });
    }
  }

  @FunctionalInterface
  private interface Trial {
    void run(SlowTill till, Book book) throws Exception;
  }

  private static void bothCashiers(Trial trial) throws Exception {
    var first = new SlowTill();
    try (var orders = Raft.inMemory("orders").open(first.machine())) {
      trial.run(first, Cashiers.orders(orders));
    }

    var second = new SlowTill();
    var shop = Paxos.majority("orders", 1);
    try (var orders =
        shop.createClient(0, Journal.memory(), second.machine(), new RegistryNetwork())) {
      trial.run(second, Cashiers.orders(orders));
    }
  }

  @Test
  void timeoutOnEitherSideOfAdmission() throws Exception {
    bothCashiers((till, book) -> {
      var ticket = new Ticket("orders", "Ada", 7);
      var sign = new AtomicReference<>("Steve");
      var printer = new ReceiptPrinter();
      var checkout = new Checkout(time -> sign.get(), book, printer::printOnce);
      assertThrows(
          TimeoutException.class, () -> checkout.place(ticket, Deadline.after(Duration.ZERO)));
      assertTrue(ticket.order().isEmpty());

      try {
        var deadline = Deadline.after(Duration.ofMillis(250));
        assertThrows(SaleUnknownException.class, () -> checkout.place(ticket, deadline));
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
  void leaveDuringApplicationAndKeepTheOriginalOrder() throws Exception {
    bothCashiers((till, book) -> {
      var printer = new ReceiptPrinter();
      var checkout = new Checkout(time -> "Steve", book, printer::printOnce);
      var ticket = new Ticket("orders", "Ada", 7);
      var caller = new CompletableFuture<Thread>();
      try (var callers = Executors.newVirtualThreadPerTaskExecutor()) {
        var sale =
            callers.submit(() -> {
              caller.complete(Thread.currentThread());
              assertThrowsExactly(
                  InterruptedSaleException.class,
                  () -> checkout.place(ticket, Deadline.after(WAIT)));
              return Thread.currentThread().isInterrupted();
            });

        try {
          assertTrue(till.applying.await(3, TimeUnit.SECONDS));
          caller.get().interrupt();
          assertTrue(sale.get());
          assertTrue(printer.tray().isEmpty());
        } finally {
          till.resume.countDown();
        }
      }

      var saved = ticket.order().orElseThrow();
      assertEquals(ADA, saved);
      assertEquals(FIRST, checkout.place(new Ticket(ticket.group(), saved), Deadline.after(WAIT)));
      assertEquals(List.of(FIRST), printer.tray());
    });
  }
}
