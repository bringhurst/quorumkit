package org.quorumkit.bpcon;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.io.IOException;
import java.net.InetAddress;
import java.net.ServerSocket;
import java.net.Socket;
import java.time.Duration;
import java.util.List;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.Executors;
import java.util.concurrent.FutureTask;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.TimeoutException;
import java.util.concurrent.atomic.AtomicBoolean;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.Timeout;
import org.junit.jupiter.api.condition.EnabledIfSystemProperty;
import org.quorumkit.bpcon.Client.Cashier;
import org.quorumkit.bpcon.VerificationException.Reason;
import org.quorumkit.machine.Codec;
import org.quorumkit.shop.MoonVotes;

@NullMarked
@Timeout(15)
@EnabledIfSystemProperty(named = "quorumkit.bpcon", matches = "true")
class ClientTest {
  private static final Drawing MOON = MoonVotes.drawing();
  private static final Verifier<String> NAMES = new Verifier<>(Codec.utf8());
  private static final Duration BUDGET = Duration.ofSeconds(5);
  private static final Cashier GOOD = (drawing, remaining) -> new Certificate(MoonVotes.receipt());

  // One server forwards the receipt from Go. A second route never answers. The customer must
  // finish without waiting for that route and leave the shop free to serve the next customer.
  @Test
  void aSilentCashierCannotHideTheReceipt() throws Exception {
    var entered = new CountDownLatch(1);
    var interrupted = new CountDownLatch(1);
    Cashier silent =
        (drawing, remaining) -> {
          entered.countDown();
          try {
            Thread.sleep(remaining);
            throw new TimeoutException();
          } finally {
            interrupted.countDown();
          }
        };

    var address = InetAddress.getLoopbackAddress();
    try (var shop = new ServerSocket(0, 1, address);
        var workers = Executors.newVirtualThreadPerTaskExecutor()) {
      shop.setSoTimeout(5000);
      var serve =
          workers.submit(() -> {
            try (var connection = shop.accept()) {
              connection.getOutputStream().write(MoonVotes.receipt());
            }
            return true;
          });

      Cashier online =
          (drawing, remaining) -> {
            assertTrue(Thread.currentThread().isVirtual());
            assertEquals(MOON, drawing);
            assertTrue(remaining.isPositive() && remaining.compareTo(BUDGET) <= 0);
            assertTrue(entered.await(4, TimeUnit.SECONDS));
            try (var socket = new Socket(address, shop.getLocalPort())) {
              socket.setSoTimeout(4000);
              return new Certificate(socket.getInputStream().readNBytes(Certificate.MAX_BYTES + 1));
            }
          };

      var client = new Client<>(NAMES, List.of(silent, online));
      var winner = workers.submit(() -> client.lookup(MOON, BUDGET)).get();
      assertTrue(serve.get());
      assertEquals(258L, winner.round());
      assertEquals("Steve\0", winner.value());
      assertTrue(interrupted.await(2, TimeUnit.SECONDS));
      assertFalse(shop.isClosed());
    }
  }

  @Test
  void noVoteByTheCashiersCanReplaceVerification() throws Exception {
    var bytes = MoonVotes.receipt();
    bytes[bytes.length - 1] ^= 1;
    Cashier bad = (drawing, remaining) -> new Certificate(bytes);
    Cashier closed =
        (drawing, remaining) -> {
          throw new IOException("Customer details must stay out of the result");
        };
    Cashier late =
        (drawing, remaining) -> {
          throw new TimeoutException();
        };

    var client = new Client<>(NAMES, List.of(bad, bad, closed, late));
    var failure = assertThrows(NoDecisionException.class, () -> client.lookup(MOON, BUDGET));
    assertEquals(2, failure.unavailable());
    assertEquals(2, failure.rejected(Reason.BAD_SIGNATURE));
    assertEquals(0, failure.rejected(Reason.WRONG_STATEMENT));
    assertEquals("No cashier returned a verified BPCon receipt", failure.getMessage());

    var next = new Client<>(NAMES, List.of(bad, bad, GOOD));
    assertEquals("Steve\0", next.lookup(MOON, BUDGET).value());
    var mars = new Drawing("mars", MOON.configuration(), MOON.voters(), MOON.slot());
    var wrong = assertThrows(NoDecisionException.class, () -> next.lookup(mars, BUDGET));
    assertEquals(3, wrong.rejected(Reason.WRONG_STATEMENT));
  }

  @Test
  void stopOnCodecFailure() {
    var names = new Verifier<>(Codec.of(Codec.utf8()::encode, bytes -> "Steve"));
    var client = new Client<>(names, List.of(GOOD));
    var failure = assertThrows(VerificationException.class, () -> client.lookup(MOON, BUDGET));
    assertEquals(Reason.INVALID_VALUE, failure.reason());
  }

  @Test
  void timeoutAndRetryOnTheSameClient() throws Exception {
    var closed = new AtomicBoolean(true);
    Cashier route =
        (drawing, remaining) -> {
          if (closed.get()) {
            Thread.sleep(BUDGET);
          }
          return GOOD.fetch(drawing, remaining);
        };

    var client = new Client<>(NAMES, List.of(route));
    assertThrows(TimeoutException.class, () -> client.lookup(MOON, Duration.ZERO));
    assertThrows(TimeoutException.class, () -> client.lookup(MOON, Duration.ofMillis(250)));

    closed.set(false);
    assertEquals(MOON, client.lookup(MOON, BUDGET).drawing());
  }

  @Test
  void interruptBothCallerAndCashier() throws Exception {
    var entered = new CountDownLatch(1);
    var finished = new CountDownLatch(1);
    Cashier wait =
        (drawing, remaining) -> {
          entered.countDown();
          try {
            Thread.sleep(BUDGET);
            throw new TimeoutException();
          } finally {
            finished.countDown();
          }
        };

    var client = new Client<>(NAMES, List.of(wait));
    var task =
        new FutureTask<>(() -> {
          assertThrows(InterruptedException.class, () -> client.lookup(MOON, BUDGET));
          return Thread.currentThread().isInterrupted();
        });
    var caller = Thread.startVirtualThread(task);
    assertTrue(entered.await(4, TimeUnit.SECONDS));
    caller.interrupt();
    assertTrue(task.get());
    assertTrue(finished.await(2, TimeUnit.SECONDS));
  }
}
