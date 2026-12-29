package org.quorumkit.paxos;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertInstanceOf;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.io.IOException;
import java.time.Duration;
import java.util.Arrays;
import java.util.Optional;
import java.util.concurrent.ArrayBlockingQueue;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.Executors;
import java.util.concurrent.RejectedExecutionException;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.TimeoutException;
import java.util.concurrent.atomic.AtomicBoolean;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.Timeout;
import org.quorumkit.abd.Abd;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.registry.Till;
import org.quorumkit.registry.Till.Order;
import org.quorumkit.registry.Till.Receipt;
import org.quorumkit.transport.Transport;

@NullMarked
@Timeout(15)
class ClientTest {
  private static final Order ADA = new Order("Ada", 7, "Steve");
  private static final Order BO = new Order("Bo", 3, "Shirley");
  private static final Duration SHORT = Duration.ofMillis(250);

  private record Route(String group, int peer) {}

  private static final class Network implements Transport {
    final ConcurrentHashMap<Route, Receiver> routes = new ConcurrentHashMap<>();
    final AtomicBoolean dropNext = new AtomicBoolean();
    final CountDownLatch dropped = new CountDownLatch(1);
    volatile int mute = -1;

    @Override
    public Registration bind(String group, int peer, Receiver receiver) {
      var route = new Route(group, peer);
      if (routes.putIfAbsent(route, receiver) != null) {
        throw new IllegalStateException("Address in use");
      }
      return () -> routes.remove(route, receiver);
    }

    @Override
    public void send(String group, int sender, int destination, byte[] packet) {
      if (sender == mute || dropNext.getAndSet(false)) {
        dropped.countDown();
        return;
      }

      var receiver = routes.get(new Route(group, destination));
      if (receiver != null) {
        receiver.receive(sender, packet);
        Arrays.fill(packet, (byte) 0);
      }
    }
  }

  @Test
  void aLostPrepareAndAClosedShopLeaveTheSignOpen() throws Exception {
    var network = new Network();
    var sign = Abd.singleWriter("sign", 1, 0);
    var shop = Paxos.majority("orders", 2);
    var disk = Journal.memory();

    try (var door =
        sign.createClient(0, org.quorumkit.abd.Store.inMemory(), "Moon", Codec.utf8(), network)) {
      assertThrows(
          IllegalStateException.class, () -> shop.reopenClient(0, disk, Till.machine(), network));
      try (var a = shop.createClient(0, disk, Till.machine(), network);
          var b = shop.createClient(1, Journal.memory(), Till.machine(), network);
          var callers = Executors.newVirtualThreadPerTaskExecutor()) {
        assertEquals(shop, a.group());
        assertThrows(
            IllegalStateException.class,
            () -> shop.createClient(0, Journal.memory(), Till.machine(), network));
        assertThrows(TimeoutException.class, () -> a.submit(BO, Duration.ZERO));

        network.dropNext.set(true);
        assertEquals(new Receipt(ADA, 99), callers.submit(() -> a.submit(ADA)).get());
        assertFalse(network.dropNext.get());
        assertEquals(99, b.readWithQuorum().balance());
      }

      assertEquals(1, network.routes.size());
      assertEquals("Moon", door.read());
    }
    assertTrue(network.routes.isEmpty());
  }

  @Test
  void aManagedCashierRestoresTheSameReceipts() throws Exception {
    var shop = Paxos.majority("orders", 1).withCheckpoints("till/1");
    var disk = Journal.memory();
    try (var a = shop.create(0, disk, Till.machine())) {
      a.prepare();
      a.submit(ADA);
      assertEquals(1, a.saveCheckpoint());
      a.submit(BO);
    }

    try (var a = shop.reopenClient(0, disk, Till.machine(), new Network())) {
      assertEquals(98, a.readWithQuorum().balance());
      assertEquals(new Receipt(ADA, 99), a.submit(ADA));
      assertEquals(98, a.readWithQuorum().balance());
    }
  }

  @Test
  void losingTheAssignedSlotNeverHandsAdaBosReceipt() throws Exception {
    var shop = Paxos.majority("orders", 3);
    var network = new Network();
    try (var a = shop.createClient(0, Journal.memory(), Till.machine(), network);
        var b = shop.createClient(1, Journal.memory(), Till.machine(), network);
        var c = shop.createClient(2, Journal.memory(), Till.machine(), network);
        var callers = Executors.newVirtualThreadPerTaskExecutor()) {
      assertEquals(100, a.readWithQuorum().balance());
      network.mute = 0;
      var sale =
          callers.submit(() -> assertThrows(OutcomeUnknownException.class, () -> a.submit(ADA)));
      assertTrue(network.dropped.await(3, TimeUnit.SECONDS));
      assertFalse(sale.isDone());
      assertThrows(RejectedExecutionException.class, a::readWithQuorum);

      // B and C saw none of A's accepts for slot 2. B can give that slot to Bo.
      assertEquals(new Receipt(BO, 99), b.submit(BO));
      assertInstanceOf(IOException.class, sale.get().getCause());
      network.mute = -1;
      assertEquals(new Receipt(ADA, 98), c.submit(ADA));
      assertEquals(98, a.readWithQuorum().balance());
    }
  }

  @Test
  void aLostVoteReplyCanLeaveAnOrderChosen() throws Exception {
    var shop = Paxos.majority("orders", 2);
    var network = new Network();
    var disk = Journal.memory();
    try (var b = shop.createClient(1, Journal.memory(), Till.machine(), network)) {
      try (var a = shop.createClient(0, disk, Till.machine(), network)) {
        assertEquals(100, a.readWithQuorum().balance());
        network.mute = 1;
        var lost = assertThrows(OutcomeUnknownException.class, () -> a.submit(ADA, SHORT));
        assertInstanceOf(TimeoutException.class, lost.getCause());
        assertEquals(0, network.dropped.getCount());
        assertThrows(TimeoutException.class, () -> a.readWithQuorum(SHORT));
      }

      network.mute = -1;
      try (var back = shop.reopenClient(0, disk, Till.machine(), network)) {
        assertEquals(new Receipt(BO, 98), b.submit(BO));
        assertEquals(new Receipt(ADA, 99), back.submit(ADA));
        assertEquals(98, back.readWithQuorum().balance());
      }
    }
  }

  @Test
  void anOrderCanExpireWhileTheCashierWaitsForPromises() throws Exception {
    var shop = Paxos.majority("orders", 2);
    var network = new Network();
    try (var a = shop.createClient(0, Journal.memory(), Till.machine(), network)) {
      assertThrows(TimeoutException.class, () -> a.submit(ADA, SHORT));
      try (var b = shop.createClient(1, Journal.memory(), Till.machine(), network)) {
        assertEquals(new Receipt(BO, 99), a.submit(BO));
        assertEquals(99, b.readWithQuorum().balance());
      }
    }
  }

  private static final class SlowDisk implements Journal.Storage {
    final Journal.Storage disk = Journal.memory();
    final CountDownLatch saving = new CountDownLatch(1);
    final CountDownLatch resume = new CountDownLatch(1);
    int saves;

    @Override
    public Optional<Journal.Contents> load() throws IOException {
      return disk.load();
    }

    @Override
    public void save(Journal.Cursor next, byte[] data) throws IOException {
      // Creation and the first promise precede the vote for Ada.
      if (++saves == 3) {
        saving.countDown();
        try {
          if (!resume.await(5, TimeUnit.SECONDS)) {
            throw new IOException("Test did not release the disk");
          }
        } catch (InterruptedException interrupted) {
          Thread.currentThread().interrupt();
          throw new IOException(interrupted);
        }
      }
      disk.save(next, data);
    }
  }

  @Test
  void aPrepareCanPassAWindowOfOrdersAfterTheDiskResumes() throws Exception {
    var shop = Paxos.majority("orders", 3);
    var network = new Network();
    var disk = new SlowDisk();
    var replies = new ArrayBlockingQueue<Step.Packet>(520);
    try (var a = shop.create(0, Journal.memory(), Till.machine());
        var b = shop.createClient(1, disk, Till.machine(), network);
        var c = shop.create(2, Journal.memory(), Till.machine())) {
      network.bind("orders", 0, (sender, bytes) -> replies.offer(new Step.Packet(0, bytes)));
      network.bind("orders", 2, (sender, bytes) -> replies.offer(new Step.Packet(2, bytes)));
      var inbox = network.routes.get(new Route("orders", 1));
      if (inbox == null) {
        throw new AssertionError("B never opened its door");
      }

      assertTrue(inbox.receive(0, a.prepare().outgoing().getFirst().bytes()));
      a.receive(1, replies.take().bytes());
      var accept = a.submit(ADA).outgoing().getFirst().bytes();
      assertTrue(inbox.receive(0, accept));
      try {
        assertTrue(disk.saving.await(3, TimeUnit.SECONDS));
        for (int i = 0; i < 512; i++) {
          assertTrue(inbox.receive(0, accept));
        }
        assertFalse(inbox.receive(0, accept));
        assertTrue(inbox.receive(2, c.prepare().outgoing().getLast().bytes()));

        var full = b.inbox();
        assertEquals(512, full.slots().packets());
        assertEquals(512 * accept.length, full.slots().bytes());
        assertEquals(1, full.slots().refused());
        assertEquals(1, full.recovery().packets());
        assertTrue(full.slots().lastResume().isEmpty());
      } finally {
        disk.resume.countDown();
      }

      // A gets its original vote. C gets the next reply before any repeat from A.
      assertEquals(0, replies.take().to());
      var promise = replies.take();
      assertEquals(2, promise.to());
      c.receive(1, promise.bytes());
      assertEquals(Status.Phase.LEADER, c.status().phase());
      assertEquals(0, replies.take().to());
      assertTrue(b.inbox().slots().lastResume().isPresent());
    }
  }

  @Test
  void interruptDuringASaveAndWithdrawTheNextOrderInTheQueue() throws Exception {
    var shop = Paxos.majority("orders", 1);
    var network = new Network();
    var disk = new SlowDisk();
    var caller = new CompletableFuture<Thread>();
    try (var a = shop.createClient(0, disk, Till.machine(), network);
        var callers = Executors.newVirtualThreadPerTaskExecutor()) {
      var sale =
          callers.submit(() -> {
            caller.complete(Thread.currentThread());
            assertThrows(InterruptedOrderException.class, () -> a.submit(ADA));
            return Thread.currentThread().isInterrupted();
          });
      try {
        assertTrue(disk.saving.await(3, TimeUnit.SECONDS));
        caller.get().interrupt();
        assertTrue(sale.get());
        assertThrows(TimeoutException.class, () -> a.submit(BO, SHORT));
      } finally {
        disk.resume.countDown();
      }

      assertEquals(99, a.readWithQuorum().balance());
    }
  }

  @Test
  void closeWakesTheCallerAndReleasesTheRoute() throws Exception {
    var shop = Paxos.majority("orders", 2);
    var network = new Network();
    var a = shop.createClient(0, Journal.memory(), Till.machine(), network);
    try (var b = shop.createClient(1, Journal.memory(), Till.machine(), network);
        var callers = Executors.newVirtualThreadPerTaskExecutor()) {
      assertEquals(100, a.readWithQuorum().balance());
      network.mute = 0;
      var sale =
          callers.submit(() -> assertThrows(OutcomeUnknownException.class, () -> a.submit(ADA)));
      assertTrue(network.dropped.await(3, TimeUnit.SECONDS));
      a.close();
      assertInstanceOf(IOException.class, sale.get().getCause());
      assertThrows(IllegalStateException.class, a::readWithQuorum);
      assertEquals(shop, b.group());
      assertEquals(1, network.routes.size());
    } finally {
      a.close();
    }
    assertTrue(network.routes.isEmpty());
  }

  @Test
  void theDiskCanFailAfterSavingTheSale() throws Exception {
    var shop = Paxos.majority("orders", 1);
    var network = new Network();
    var disk = Journal.memory();
    var failing =
        new Journal.Storage() {
          private int saves;

          @Override
          public Optional<Journal.Contents> load() throws IOException {
            return disk.load();
          }

          @Override
          public void save(Journal.Cursor next, byte[] data) throws IOException {
            disk.save(next, data);
            if (++saves == 3) {
              throw new IOException("Lost disk reply");
            }
          }
        };

    try (var peer = shop.createClient(0, failing, Till.machine(), network)) {
      var lost = assertThrows(OutcomeUnknownException.class, () -> peer.submit(ADA));
      assertEquals(
          "Lost disk reply", assertInstanceOf(IOException.class, lost.getCause()).getMessage());
      assertThrows(IllegalStateException.class, peer::readWithQuorum);
    }

    try (var back = shop.reopenClient(0, disk, Till.machine(), network)) {
      assertEquals(99, back.readWithQuorum().balance());
      assertEquals(new Receipt(ADA, 99), back.submit(ADA));
    }
  }

  @Test
  void aTakeoverSendsTheSecondBatchBeforeServingTheRead() throws Exception {
    var shop = Paxos.majority("orders", 2);
    var network = new Network();
    var till = StateMachine.returningNewState(0L, Codec.int64(), Long::sum);
    var disk = Journal.memory();
    try (var a = shop.createClient(0, Journal.memory(), till, network)) {
      try (var b = shop.createClient(1, disk, till, network)) {
        assertEquals(shop, b.group());
        for (long i = 1; i <= 257; ++i) {
          assertEquals(i, a.submit(1L));
        }
      }

      try (var back = shop.reopenClient(1, disk, till, network)) {
        assertEquals(257L, back.readWithQuorum());
        assertEquals(258L, back.submit(1L));
      }
    }
  }

  @Test
  void anOversizedOrderNeverReachesTheLog() throws Exception {
    var shop = Paxos.majority("orders", 1);
    var names = StateMachine.returningNewState("Moon", Codec.utf8(), (before, after) -> after);
    try (var peer = shop.createClient(0, Journal.memory(), names, new Network())) {
      assertThrows(IllegalArgumentException.class, () -> peer.submit("a".repeat(1025)));
      assertEquals("Moon", peer.readWithQuorum());
      assertEquals("", peer.submit(""));
    }
  }
}
