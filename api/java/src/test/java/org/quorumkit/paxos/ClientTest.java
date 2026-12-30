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
import org.quorumkit.registry.Till.Receipt;
import org.quorumkit.registry.Till.Request;
import org.quorumkit.transport.Transport;

@NullMarked
@Timeout(15)
class ClientTest {
  private static final Request ALICE = new Request("Alice", 7, "Steve");
  private static final Request BOB = new Request("Bob", 3, "Shirley");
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
  void closingTheFeeBookAfterALostPrepareLeavesTheBoardOpen() throws Exception {
    var network = new Network();
    var sign = Abd.singleWriter("sign", 1, 0);
    var groupSpec = Paxos.majority("fees", 2);
    var disk = Journal.memory();

    try (var door =
        sign.createClient(0, org.quorumkit.abd.Store.inMemory(), "Gale", Codec.utf8(), network)) {
      assertThrows(
          IllegalStateException.class,
          () -> groupSpec.reopenClient(0, disk, Till.machine(), network));
      try (var a = groupSpec.createClient(0, disk, Till.machine(), network);
          var b = groupSpec.createClient(1, Journal.memory(), Till.machine(), network);
          var callers = Executors.newVirtualThreadPerTaskExecutor()) {
        assertEquals(groupSpec, a.group());
        assertThrows(
            IllegalStateException.class,
            () -> groupSpec.createClient(0, Journal.memory(), Till.machine(), network));
        assertThrows(TimeoutException.class, () -> a.submit(BOB, Duration.ZERO));

        network.dropNext.set(true);
        assertEquals(new Receipt(ALICE, 99), callers.submit(() -> a.submit(ALICE)).get());
        assertFalse(network.dropNext.get());
        assertEquals(99, b.readWithQuorum().balance());
      }

      assertEquals(1, network.routes.size());
      assertEquals("Gale", door.read());
    }
    assertTrue(network.routes.isEmpty());
  }

  @Test
  void aManagedCashierRestoresTheSameReceipts() throws Exception {
    var groupSpec = Paxos.majority("fees", 1).withCheckpoints("till/1");
    var disk = Journal.memory();
    try (var a = groupSpec.create(0, disk, Till.machine())) {
      a.prepare();
      a.submit(ALICE);
      assertEquals(1, a.saveCheckpoint());
      a.submit(BOB);
    }

    try (var a = groupSpec.reopenClient(0, disk, Till.machine(), new Network())) {
      assertEquals(98, a.readWithQuorum().balance());
      assertEquals(new Receipt(ALICE, 99), a.submit(ALICE));
      assertEquals(98, a.readWithQuorum().balance());
    }
  }

  @Test
  void saveBetweenPaymentsAndRecoverTheFirstReply() throws Exception {
    var fees = Paxos.majority("fees", 1).withCheckpoints("till/1");
    var disk = Journal.memory();
    var wait = Duration.ofSeconds(5);
    try (var a = fees.createClient(0, disk, Till.machine(), new Network())) {
      assertEquals(new Client.Checkpoint(0, /* advanced= */ false), a.saveCheckpoint(wait));
      assertEquals(new Receipt(ALICE, 99), a.submit(ALICE));
      assertEquals(new Client.Checkpoint(1, /* advanced= */ true), a.saveCheckpoint(wait));
      assertTrue(a.progress().status().checkpointBytes() > 0);
      assertEquals(new Receipt(BOB, 98), a.submit(BOB));
    }

    try (var back = fees.reopenClient(0, disk, Till.machine(), new Network())) {
      assertEquals(new Receipt(ALICE, 99), back.submit(ALICE));
      assertEquals(98, back.readWithQuorum().balance());
      assertEquals(new Client.Checkpoint(4, /* advanced= */ true), back.saveCheckpoint(wait));
    }

    var full = Paxos.majority("fees", 1);
    try (var a = full.createClient(0, Journal.memory(), Till.machine(), new Network())) {
      assertThrows(IllegalStateException.class, () -> a.saveCheckpoint(wait));
      assertEquals(new Receipt(ALICE, 99), a.submit(ALICE));
    }
  }

  @Test
  void saveWaitsForTheReadMarker() throws Exception {
    var group = Paxos.majority("fees", 2).withCheckpoints("till/1");
    var network = new Network();
    var wait = Duration.ofSeconds(5);
    try (var a = group.createClient(0, Journal.memory(), Till.machine(), network);
        var b = group.createClient(1, Journal.memory(), Till.machine(), network);
        var calls = Executors.newVirtualThreadPerTaskExecutor()) {
      assertEquals(new Receipt(ALICE, 99), a.submit(ALICE));
      network.mute = 0;
      var reading = calls.submit(() -> a.readWithQuorum(wait));
      assertTrue(network.dropped.await(2, TimeUnit.SECONDS));
      assertEquals(2, a.progress().status().issued().orElseThrow());
      assertThrows(TimeoutException.class, () -> a.saveCheckpoint(SHORT));
      assertEquals(0, a.progress().status().cut());
      assertEquals(0, a.progress().waiting());

      network.mute = -1;
      assertEquals(99, reading.get().balance());
      assertEquals(new Client.Checkpoint(2, /* advanced= */ true), a.saveCheckpoint(wait));
      assertEquals(99, b.readWithQuorum(wait).balance());
    }
  }

  @Test
  void losingTheAssignedSlotNeverGivesAliceBobsReceipt() throws Exception {
    var groupSpec = Paxos.majority("fees", 3);
    var network = new Network();
    try (var a = groupSpec.createClient(0, Journal.memory(), Till.machine(), network);
        var b = groupSpec.createClient(1, Journal.memory(), Till.machine(), network);
        var c = groupSpec.createClient(2, Journal.memory(), Till.machine(), network);
        var callers = Executors.newVirtualThreadPerTaskExecutor()) {
      assertEquals(100, a.readWithQuorum().balance());
      network.mute = 0;
      var charge =
          callers.submit(() -> assertThrows(OutcomeUnknownException.class, () -> a.submit(ALICE)));
      assertTrue(network.dropped.await(3, TimeUnit.SECONDS));
      assertFalse(charge.isDone());
      assertThrows(RejectedExecutionException.class, a::readWithQuorum);

      // B and C saw none of A's accepts for slot 2. B can give that slot to Bob.
      assertEquals(new Receipt(BOB, 99), b.submit(BOB));

      // The slot matches. The command does not. Alice still needs her own receipt.
      assertInstanceOf(IOException.class, charge.get().getCause());
      network.mute = -1;
      assertEquals(new Receipt(ALICE, 98), c.submit(ALICE));
      assertEquals(98, a.readWithQuorum().balance());
    }
  }

  @Test
  void aLostVoteReplyCanLeaveARequestChosen() throws Exception {
    var groupSpec = Paxos.majority("fees", 2);
    var network = new Network();
    var disk = Journal.memory();
    try (var b = groupSpec.createClient(1, Journal.memory(), Till.machine(), network)) {
      try (var a = groupSpec.createClient(0, disk, Till.machine(), network)) {
        assertEquals(100, a.readWithQuorum().balance());
        network.mute = 1;
        var lost = assertThrows(OutcomeUnknownException.class, () -> a.submit(ALICE, SHORT));
        assertInstanceOf(TimeoutException.class, lost.getCause());
        assertEquals(0, network.dropped.getCount());
        assertThrows(TimeoutException.class, () -> a.readWithQuorum(SHORT));
      }

      network.mute = -1;
      try (var back = groupSpec.reopenClient(0, disk, Till.machine(), network)) {
        assertEquals(new Receipt(BOB, 98), b.submit(BOB));
        assertEquals(new Receipt(ALICE, 99), back.submit(ALICE));
        assertEquals(98, back.readWithQuorum().balance());
      }
    }
  }

  @Test
  void aRequestCanExpireWhileTheCashierWaitsForPromises() throws Exception {
    var groupSpec = Paxos.majority("fees", 2);
    var network = new Network();
    try (var a = groupSpec.createClient(0, Journal.memory(), Till.machine(), network)) {
      assertThrows(TimeoutException.class, () -> a.submit(ALICE, SHORT));
      try (var b = groupSpec.createClient(1, Journal.memory(), Till.machine(), network)) {
        assertEquals(new Receipt(BOB, 99), a.submit(BOB));
        assertEquals(99, b.readWithQuorum().balance());
      }
    }
  }

  private static final class SlowDisk implements Journal.Storage {
    final Journal.Storage disk = Journal.memory();
    final CountDownLatch saving = new CountDownLatch(1);
    final CountDownLatch resume = new CountDownLatch(1);
    int saves;
    int pauseAt = 3;

    @Override
    public Optional<Journal.Contents> load() throws IOException {
      return disk.load();
    }

    @Override
    public void save(Journal.Cursor next, byte[] data) throws IOException {
      // Creation and the first promise precede the vote for Alice. Her checkpoint is fourth.
      if (++saves == pauseAt) {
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
  void aSecondWaiterCanLeaveWhileTheCheckpointIsOnDisk() throws Exception {
    var group = Paxos.majority("fees", 1).withCheckpoints("till/1");
    var disk = new SlowDisk();
    disk.pauseAt = 4;
    var wait = Duration.ofSeconds(5);
    try (var a = group.createClient(0, disk, Till.machine(), new Network());
        var callers = Executors.newVirtualThreadPerTaskExecutor()) {
      assertEquals(new Receipt(ALICE, 99), a.submit(ALICE));
      var first = callers.submit(() -> a.saveCheckpoint(wait));
      try {
        assertTrue(disk.saving.await(2, TimeUnit.SECONDS));
        assertTrue(a.progress().saving());
        assertEquals(0, a.progress().status().cut());
        assertThrows(TimeoutException.class, () -> a.saveCheckpoint(SHORT));
        assertEquals(1, a.progress().waiting());
      } finally {
        disk.resume.countDown();
      }

      assertEquals(new Client.Checkpoint(1, /* advanced= */ true), first.get());
      assertEquals(4, disk.saves);
      assertFalse(a.progress().saving());
      assertEquals(1, a.progress().status().cut());
    }
  }

  @Test
  void failureAfterPublicationLeavesTheOldViewUntilReopen() throws Exception {
    var group = Paxos.majority("fees", 1).withCheckpoints("till/1");
    var disk = Journal.memory();
    var broken =
        new Journal.Storage() {
          @Override
          public Optional<Journal.Contents> load() throws IOException {
            return disk.load();
          }

          @Override
          public void save(Journal.Cursor next, byte[] data) throws IOException {
            disk.save(next, data);
            if (next.base() > 1) {
              throw new IOException("Lost contact with the disk");
            }
          }
        };

    try (var a = group.createClient(0, broken, Till.machine(), new Network())) {
      assertEquals(new Receipt(ALICE, 99), a.submit(ALICE));
      var failure = assertThrows(IOException.class, () -> a.saveCheckpoint(SHORT));
      assertEquals("Lost contact with the disk", failure.getMessage());
      assertEquals(0, a.progress().status().cut());
      assertEquals(failure.toString(), a.progress().failure().orElseThrow());
    }

    try (var back = group.reopenClient(0, disk, Till.machine(), new Network())) {
      assertEquals(1, back.progress().status().cut());
      assertEquals(new Receipt(ALICE, 99), back.submit(ALICE));
      assertEquals(99, back.readWithQuorum().balance());
    }
  }

  @Test
  void aPrepareCanPassAWindowOfRequestsAfterTheDiskResumes() throws Exception {
    var groupSpec = Paxos.majority("fees", 3);
    var network = new Network();
    var disk = new SlowDisk();
    var replies = new ArrayBlockingQueue<Step.Packet>(520);
    try (var a = groupSpec.create(0, Journal.memory(), Till.machine());
        var b = groupSpec.createClient(1, disk, Till.machine(), network);
        var c = groupSpec.create(2, Journal.memory(), Till.machine())) {
      network.bind("fees", 0, (sender, bytes) -> replies.offer(new Step.Packet(0, bytes)));
      network.bind("fees", 2, (sender, bytes) -> replies.offer(new Step.Packet(2, bytes)));
      var inbox = network.routes.get(new Route("fees", 1));
      if (inbox == null) {
        throw new AssertionError("B never opened its door");
      }

      assertTrue(inbox.receive(0, a.prepare().outgoing().getFirst().bytes()));
      a.receive(1, replies.take().bytes());
      var accept = a.submit(ALICE).outgoing().getFirst().bytes();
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
  void interruptDuringASaveAndWithdrawTheNextRequestInTheQueue() throws Exception {
    var groupSpec = Paxos.majority("fees", 1);
    var network = new Network();
    var disk = new SlowDisk();
    var caller = new CompletableFuture<Thread>();
    try (var a = groupSpec.createClient(0, disk, Till.machine(), network);
        var callers = Executors.newVirtualThreadPerTaskExecutor()) {
      var charge =
          callers.submit(() -> {
            caller.complete(Thread.currentThread());
            assertThrows(InterruptedOrderException.class, () -> a.submit(ALICE));
            return Thread.currentThread().isInterrupted();
          });
      try {
        assertTrue(disk.saving.await(3, TimeUnit.SECONDS));
        caller.get().interrupt();
        assertTrue(charge.get());
        assertThrows(TimeoutException.class, () -> a.submit(BOB, SHORT));
      } finally {
        disk.resume.countDown();
      }

      assertEquals(99, a.readWithQuorum().balance());
    }
  }

  @Test
  void closeWakesTheCallerAndReleasesTheRoute() throws Exception {
    var groupSpec = Paxos.majority("fees", 2);
    var network = new Network();
    var a = groupSpec.createClient(0, Journal.memory(), Till.machine(), network);
    try (var b = groupSpec.createClient(1, Journal.memory(), Till.machine(), network);
        var callers = Executors.newVirtualThreadPerTaskExecutor()) {
      assertEquals(100, a.readWithQuorum().balance());
      network.mute = 0;
      var charge =
          callers.submit(() -> assertThrows(OutcomeUnknownException.class, () -> a.submit(ALICE)));
      assertTrue(network.dropped.await(3, TimeUnit.SECONDS));
      a.close();
      assertInstanceOf(IOException.class, charge.get().getCause());
      assertThrows(IllegalStateException.class, a::readWithQuorum);
      assertEquals(groupSpec, b.group());
      assertEquals(1, network.routes.size());
    } finally {
      a.close();
    }
    assertTrue(network.routes.isEmpty());
  }

  @Test
  void theDiskCanFailAfterSavingTheCharge() throws Exception {
    var groupSpec = Paxos.majority("fees", 1);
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

    try (var peer = groupSpec.createClient(0, failing, Till.machine(), network)) {
      var lost = assertThrows(OutcomeUnknownException.class, () -> peer.submit(ALICE));
      assertEquals(
          "Lost disk reply", assertInstanceOf(IOException.class, lost.getCause()).getMessage());
      assertThrows(IllegalStateException.class, peer::readWithQuorum);
    }

    try (var back = groupSpec.reopenClient(0, disk, Till.machine(), network)) {
      assertEquals(99, back.readWithQuorum().balance());
      assertEquals(new Receipt(ALICE, 99), back.submit(ALICE));
    }
  }

  @Test
  void aTakeoverSendsTheSecondBatchBeforeServingTheRead() throws Exception {
    var groupSpec = Paxos.majority("fees", 2);
    var network = new Network();
    var till = StateMachine.returningNewState(0L, Codec.int64(), Long::sum);
    var disk = Journal.memory();
    try (var a = groupSpec.createClient(0, Journal.memory(), till, network)) {
      try (var b = groupSpec.createClient(1, disk, till, network)) {
        assertEquals(groupSpec, b.group());
        for (long i = 1; i <= 257; ++i) {
          assertEquals(i, a.submit(1L));
        }
      }

      try (var back = groupSpec.reopenClient(1, disk, till, network)) {
        assertEquals(257L, back.readWithQuorum());
        assertEquals(258L, back.submit(1L));
      }
    }
  }

  @Test
  void anOversizedRequestNeverReachesTheLog() throws Exception {
    var groupSpec = Paxos.majority("fees", 1);
    var names = StateMachine.returningNewState("Gale", Codec.utf8(), (before, after) -> after);
    try (var peer = groupSpec.createClient(0, Journal.memory(), names, new Network())) {
      assertThrows(IllegalArgumentException.class, () -> peer.submit("a".repeat(1025)));
      assertEquals("Gale", peer.readWithQuorum());
      assertEquals("", peer.submit(""));
    }
  }
}
