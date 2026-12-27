package org.quorumkit.transport;

import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertInstanceOf;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.io.IOException;
import java.net.InetAddress;
import java.net.ServerSocket;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.time.Duration;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.CompletionException;
import java.util.concurrent.CompletionStage;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.ExecutionException;
import java.util.concurrent.Executors;
import java.util.concurrent.RejectedExecutionException;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.TimeoutException;
import java.util.concurrent.atomic.AtomicInteger;
import javax.net.ssl.SSLHandshakeException;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.Timeout;
import org.junit.jupiter.api.condition.EnabledIfSystemProperty;
import org.junit.jupiter.api.io.TempDir;
import org.quorumkit.abd.Abd;
import org.quorumkit.abd.Store;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.paxos.Journal;
import org.quorumkit.paxos.Paxos;
import org.quorumkit.raft.CommitPosition;
import org.quorumkit.raft.Raft;

/// Can an old reply complete the next sale? Leave a request at B, close A and start A again on the
/// same port. Finish the two requests in reverse order.
@NullMarked
@Timeout(20)
class TlsTest {
  private static final String GROUP = "night shift";
  private static final String A = "New York";
  private static final String B = "Zürich";
  private static final Duration WAIT = Duration.ofSeconds(5);
  private static final Tls.Receiver ECHO =
      (from, request) -> CompletableFuture.completedFuture(request);

  private record Pair(Path a, Path b) {}

  private static Pair enroll(Path home, String left, String right) throws Exception {
    var a = Files.createDirectories(home.resolve("a"));
    var b = Files.createDirectories(home.resolve("b"));
    for (var name : List.of("a", "b")) {
      var keys = home.resolve(name);
      var identity =
          new ProcessBuilder(
                  "openssl",
                  "req",
                  "-new",
                  "-x509",
                  "-newkey",
                  "ML-DSA-65",
                  "-noenc",
                  "-days",
                  "1",
                  "-subj",
                  "/CN=" + name,
                  "-addext",
                  "basicConstraints=CA:FALSE",
                  "-keyout",
                  "identity.key",
                  "-out",
                  name + ".pem")
              .directory(keys.toFile())
              .redirectError(ProcessBuilder.Redirect.INHERIT)
              .start();
      try {
        assertTrue(identity.waitFor(WAIT));
        assertEquals(0, identity.exitValue());
      } finally {
        identity.destroyForcibly();
      }
    }

    Files.copy(a.resolve("a.pem"), b.resolve("a.pem"));
    Files.copy(b.resolve("b.pem"), a.resolve("b.pem"));

    var ip = InetAddress.getByAddress(new byte[] {127, 0, 0, 1});
    try (var first = new ServerSocket(0, 1, ip);
        var second = new ServerSocket(0, 1, ip)) {
      var roster =
          String.format(
              Locale.ROOT,
              "127.0.0.1 %d a.pem %s%n127.0.0.1 %d b.pem %s%n",
              first.getLocalPort(),
              left,
              second.getLocalPort(),
              right);

      Files.writeString(a.resolve("peers"), roster);
      Files.writeString(b.resolve("peers"), roster);
    }
    return new Pair(a, b);
  }

  @Test
  void checkNamesAndTimeoutBeforeOpening(@TempDir Path home) {
    for (var time :
        List.of(
            Duration.ZERO,
            Duration.ofNanos(1_500_000),
            Duration.ofSeconds(61),
            Duration.ofSeconds(Long.MAX_VALUE))) {
      assertThrows(IllegalArgumentException.class, () -> new Tls(home, time));
    }

    var link = new Tls(home, WAIT);
    for (var name : List.of("", "a\0b", "\ud800", "π".repeat(129))) {
      assertThrows(IllegalArgumentException.class, () -> link.bind(name, A, ECHO));
      assertThrows(IllegalArgumentException.class, () -> link.bind(GROUP, name, ECHO));
    }

    var reason = Boolean.getBoolean("quorumkit.transport") ? "roster" : "-Ptransport=true";
    for (int attempt = 0; attempt < 2; attempt++) {
      var error = assertThrows(IllegalStateException.class, () -> link.bind(GROUP, A, ECHO));
      assertTrue(error.toString().contains(reason));
    }
  }

  private static void failed(Class<? extends Throwable> type, CompletionStage<byte[]> call) {
    var failure = assertThrows(ExecutionException.class, call.toCompletableFuture()::get);
    assertInstanceOf(type, failure.getCause());
  }

  @Test
  @EnabledIfSystemProperty(named = "quorumkit.transport", matches = "true")
  void checkRoutesAndCopyBothPackets(@TempDir Path home) throws Exception {
    var keys = enroll(home, A, B);
    var a = new Tls(keys.a(), WAIT);
    var b = new Tls(keys.b(), WAIT);
    var sender = new CompletableFuture<String>();
    var packet = new CompletableFuture<byte[]>();
    var answer = new CompletableFuture<byte[]>();
    failed(IllegalStateException.class, a.send(GROUP, A, B, new byte[0]));
    assertThrows(IllegalStateException.class, () -> a.bind(GROUP, B, ECHO));

    try (var first = a.bind(GROUP, A, ECHO);
        var second =
            b.bind(
                GROUP,
                B,
                (from, bytes) -> {
                  sender.complete(from);
                  packet.complete(bytes);
                  return answer;
                })) {
      assertThrows(IllegalStateException.class, () -> a.bind(GROUP, A, ECHO));
      var duplicate = new Tls(keys.a(), WAIT);
      assertTrue(
          assertThrows(IllegalStateException.class, () -> duplicate.bind(GROUP, A, ECHO))
              .toString()
              .contains("bind"));

      failed(IllegalArgumentException.class, a.send("other", A, B, new byte[0]));
      failed(IllegalArgumentException.class, a.send(GROUP, B, A, new byte[0]));
      failed(IllegalArgumentException.class, a.send(GROUP, A, "absent", new byte[0]));
      failed(IllegalArgumentException.class, a.send(GROUP, A, B + "\0x", new byte[0]));

      byte[] order = {0, -1};
      var call = a.send(GROUP, A, B, order).toCompletableFuture();
      order[0]++;
      assertEquals(A, sender.get());
      assertArrayEquals(new byte[] {0, -1}, packet.get());
      assertArrayEquals(new byte[0], b.send(GROUP, B, A, new byte[0]).toCompletableFuture().get());

      byte[] receipt = {-1, 0};
      answer.complete(receipt);
      receipt[0]++;
      assertArrayEquals(new byte[] {-1, 0}, call.get());
    }
  }

  @Test
  @EnabledIfSystemProperty(named = "quorumkit.transport", matches = "true")
  void repliesCanOvertakeOrMissTheirCaller(@TempDir Path home) throws Exception {
    var keys = enroll(home, A, B);
    var a = new Tls(keys.a(), WAIT);
    var b = new Tls(keys.b(), WAIT);
    var seen = new CountDownLatch(2);
    var late = new CompletableFuture<byte[]>();
    try (var server =
        b.bind(
            GROUP,
            B,
            (sender, bytes) -> {
              if (bytes.length == 0) {
                seen.countDown();
                return late;
              }
              return CompletableFuture.completedFuture(bytes);
            })) {
      var old = a.bind(GROUP, A, ECHO);
      try (old) {
        var canceled = a.send(GROUP, A, B, new byte[0]);
        var abandoned = a.send(GROUP, A, B, new byte[0]);
        assertTrue(seen.await(3, TimeUnit.SECONDS));
        assertTrue(canceled.toCompletableFuture().cancel(false));
        assertArrayEquals(
            new byte[] {1}, a.send(GROUP, A, B, new byte[] {1}).toCompletableFuture().get());
        old.close();
        failed(IllegalStateException.class, abandoned);
      }

      try (var fresh = a.bind(GROUP, A, ECHO)) {
        old.close();
        assertArrayEquals(
            new byte[] {2}, a.send(GROUP, A, B, new byte[] {2}).toCompletableFuture().get());
        late.complete(new byte[] {9});
        assertArrayEquals(
            new byte[] {3}, a.send(GROUP, A, B, new byte[] {3}).toCompletableFuture().get());
      }
    }
  }

  @Test
  @EnabledIfSystemProperty(named = "quorumkit.transport", matches = "true")
  void congestionAndTimeoutLeaveOtherCallsAlone(@TempDir Path home) throws Exception {
    var keys = enroll(home, A, B);
    var a = new Tls(keys.a(), Duration.ofSeconds(1));
    var b = new Tls(keys.b(), WAIT);
    var seen = new CountDownLatch(8);
    var stalled = new CompletableFuture<byte[]>();
    try (var client = a.bind(GROUP, A, ECHO);
        var server =
            b.bind(
                GROUP,
                B,
                (sender, bytes) -> {
                  seen.countDown();
                  return stalled;
                })) {
      var calls = new ArrayList<CompletionStage<byte[]>>();
      for (int i = 0; i < 8; i++) {
        calls.add(a.send(GROUP, A, B, new byte[0]));
      }
      assertTrue(seen.await(3, TimeUnit.SECONDS));
      failed(RejectedExecutionException.class, a.send(GROUP, A, B, new byte[0]));
      assertArrayEquals(new byte[0], b.send(GROUP, B, A, new byte[0]).toCompletableFuture().get());

      for (var call : calls) {
        failed(TimeoutException.class, call);
      }
      stalled.complete(new byte[] {1});
      assertArrayEquals(
          new byte[] {2}, b.send(GROUP, B, A, new byte[] {2}).toCompletableFuture().get());
    }
  }

  @Test
  @EnabledIfSystemProperty(named = "quorumkit.transport", matches = "true")
  void aForeignGroupAndARefusalLeaveTheListenerOpen(@TempDir Path home) throws Exception {
    var keys = enroll(home, A, B);
    var a = new Tls(keys.a(), WAIT);
    var b = new Tls(keys.b(), WAIT);
    var received = new AtomicInteger();
    try (var client = a.bind(GROUP, A, ECHO)) {
      try (var other =
          b.bind(
              "other",
              B,
              (sender, data) -> {
                received.incrementAndGet();
                return CompletableFuture.completedFuture(data);
              })) {
        failed(IOException.class, a.send(GROUP, A, B, new byte[0]));
        assertEquals(0, received.get());
      }

      try (var server =
          b.bind(
              GROUP,
              B,
              (sender, bytes) ->
                  switch (received.incrementAndGet()) {
                    case 1 -> throw new IllegalArgumentException("Bad packet");
                    case 2 -> CompletableFuture.failedFuture(new IOException("Disk stopped"));
                    default -> CompletableFuture.completedFuture(bytes);
                  })) {
        failed(IOException.class, a.send(GROUP, A, B, new byte[0]));
        failed(IOException.class, a.send(GROUP, A, B, new byte[0]));
        assertArrayEquals(
            new byte[0], a.send(GROUP, A, B, new byte[0]).toCompletableFuture().get());
      }
    }
  }

  @Test
  @EnabledIfSystemProperty(named = "quorumkit.transport", matches = "true")
  void checkThePinAgainAfterReopening(@TempDir Path home) throws Exception {
    var keys = enroll(home.resolve("shop"), A, B);
    var foreign = enroll(home.resolve("foreign"), A, B);
    var a = new Tls(keys.a(), WAIT);
    var b = new Tls(keys.b(), WAIT);
    var pin = keys.a().resolve("b.pem");
    var received = new AtomicInteger();

    try (var server =
        b.bind(
            GROUP,
            B,
            (sender, bytes) -> {
              received.incrementAndGet();
              return CompletableFuture.completedFuture(bytes);
            })) {
      Files.copy(foreign.b().resolve("b.pem"), pin, StandardCopyOption.REPLACE_EXISTING);
      try (var client = a.bind(GROUP, A, ECHO)) {
        failed(SSLHandshakeException.class, a.send(GROUP, A, B, new byte[0]));
        assertEquals(0, received.get());
      }

      Files.copy(keys.b().resolve("b.pem"), pin, StandardCopyOption.REPLACE_EXISTING);
      try (var client = a.bind(GROUP, A, ECHO)) {
        assertArrayEquals(
            new byte[0], a.send(GROUP, A, B, new byte[0]).toCompletableFuture().get());
        assertEquals(1, received.get());
      }
    }
  }

  @Test
  @EnabledIfSystemProperty(named = "quorumkit.transport", matches = "true")
  void aContinuationCanCallAgainAndCloseTheRoute(@TempDir Path home) throws Exception {
    var keys = enroll(home, A, B);
    var a = new Tls(keys.a(), WAIT);
    var b = new Tls(keys.b(), WAIT);
    var release = new CompletableFuture<byte[]>();
    var client = a.bind(GROUP, A, ECHO);

    try (client;
        var server =
            b.bind(
                GROUP,
                B,
                (sender, bytes) ->
                    bytes.length == 0 ? release : CompletableFuture.completedFuture(bytes))) {
      var done =
          a.send(GROUP, A, B, new byte[0])
              .thenRun(() -> {
                var next = a.send(GROUP, A, B, new byte[] {7}).toCompletableFuture();
                assertArrayEquals(new byte[] {7}, next.orTimeout(3, TimeUnit.SECONDS).join());
                client.close();
              });
      release.complete(new byte[0]);
      done.toCompletableFuture().get();
      failed(IllegalStateException.class, a.send(GROUP, A, B, new byte[0]));
    }
  }

  @Test
  @EnabledIfSystemProperty(named = "quorumkit.transport", matches = "true")
  void releaseTheStoreAfterAListenerFailure(@TempDir Path home) throws Exception {
    var keys = enroll(home.resolve("keys"), A, B);
    var rule = StateMachine.returningNewState(0L, Codec.int64(), Long::sum);
    var a =
        Raft.group(GROUP)
            .localPeer(A)
            .directory(home.resolve("store"))
            .transport(org.quorumkit.raft.Transport.tls(keys.a(), WAIT));
    var b =
        Raft.group(GROUP)
            .localPeer(B)
            .directory(home.resolve("learner"))
            .transport(org.quorumkit.raft.Transport.tls(keys.b(), WAIT));

    try (var busy = new Tls(keys.a(), WAIT).bind(GROUP, A, ECHO)) {
      var failure = assertThrows(CompletionException.class, () -> a.bootstrap(A).open(rule));
      assertTrue(failure.toString().contains("bind"));
    }

    CommitPosition sale;
    try (var leader = a.open(rule);
        var learner = b.joinAsLearner().open(rule)) {
      var term = leader.awaitLeadership(WAIT);
      term.addVoter(B, WAIT);

      sale = term.submitWithPosition(7L).position();
      assertEquals(7L, learner.readAtLeast(sale, WAIT));
    }

    // Both voters must come back to confirm the commit after restart.
    try (var first = a.open(rule);
        var second = b.open(rule)) {
      assertEquals(7L, first.readAtLeast(sale, WAIT));
      assertEquals(7L, second.readAtLeast(sale, WAIT));
    }
  }

  @Test
  @EnabledIfSystemProperty(named = "quorumkit.transport", matches = "true")
  void numberedPeersRejectAliasesAndAcknowledgeOnlyQueuedPackets(@TempDir Path home)
      throws Exception {
    for (var name : List.of("01", "1")) {
      var keys = enroll(home.resolve(name), name, "2");
      var a = new Tls(keys.a(), WAIT);
      var b = Transport.tls(keys.b(), WAIT);
      var senders = new ArrayList<Integer>();

      try (var client = a.bind(GROUP, name, ECHO);
          var server =
              b.bind(
                  GROUP,
                  2,
                  (sender, packet) -> {
                    senders.add(sender);
                    return packet.length > 0;
                  })) {
        failed(IOException.class, a.send(GROUP, name, "2", new byte[0]));

        var second = a.send(GROUP, name, "2", new byte[] {1});
        if (name.equals("1")) {
          assertArrayEquals(new byte[0], second.toCompletableFuture().get());
        } else {
          failed(IOException.class, second);
        }
      }

      assertEquals(name.equals("1") ? List.of(1, 1) : List.of(), senders);
    }
  }

  @Test
  @EnabledIfSystemProperty(named = "quorumkit.transport", matches = "true")
  void closingTheSignLeavesTheOrderBookOpen(@TempDir Path home) throws Exception {
    var doors = enroll(home.resolve("sign"), "0", "1");
    var desks = enroll(home.resolve("till"), "0", "1");
    var sign = Abd.singleWriter("sign", 2, 0);
    var book = Paxos.majority("book", 2);
    var rule = StateMachine.returningNewState(0L, Codec.int64(), Long::sum);
    try (var orders = book.createClient(0, Journal.memory(), rule, Transport.tls(desks.a(), WAIT));
        var other = book.createClient(1, Journal.memory(), rule, Transport.tls(desks.b(), WAIT))) {
      try (var a =
              sign.createClient(
                  0, Store.inMemory(), "Moon", Codec.utf8(), Transport.tls(doors.a(), WAIT));
          var b =
              sign.createClient(
                  1, Store.inMemory(), "Moon", Codec.utf8(), Transport.tls(doors.b(), WAIT));
          var users = Executors.newVirtualThreadPerTaskExecutor()) {
        var sale = users.submit(() -> orders.submit(3L));
        a.write("Steve");
        assertEquals("Steve", b.read());
        assertEquals(3L, sale.get());
      }
      assertEquals(3L, other.readWithQuorum());
      assertEquals(5L, other.submit(2L));
    }
  }
}
