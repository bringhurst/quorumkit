package org.quorumkit.abd;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertInstanceOf;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.io.IOException;
import java.time.Duration;
import java.util.Arrays;
import java.util.Optional;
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
import org.quorumkit.machine.Codec;
import org.quorumkit.transport.Transport;

@NullMarked
@Timeout(15)
class ClientTest {
  private static final Codec<String> NAMES = Codec.utf8();

  private record Route(String group, int peer) {}

  private static final class Network implements Transport {
    final ConcurrentHashMap<Route, Receiver> routes = new ConcurrentHashMap<>();
    final CountDownLatch sent = new CountDownLatch(1);
    final AtomicBoolean loseNext = new AtomicBoolean();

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
      sent.countDown();
      var peer = routes.get(new Route(group, destination));
      if (peer != null && !loseNext.getAndSet(false)) {
        peer.receive(sender, packet);
        Arrays.fill(packet, (byte) 0);
      }
    }
  }

  @Test
  void aLostPacketAndARestartLeaveOtherGroupsRunning() throws Exception {
    var network = new Network();
    var sign = Abd.singleWriter("sign", 2, 0);
    var hours = Abd.singleWriter("hours", 1, 0);
    var disk = Store.inMemory();
    try (var other = hours.createClient(0, Store.inMemory(), "Open", NAMES, network);
        var bob = sign.createClient(1, Store.inMemory(), "Gale", NAMES, network)) {
      assertThrows(IllegalStateException.class, () -> bob.write("Shirley"));
      assertThrows(
          IllegalStateException.class, () -> sign.reopenClient(0, disk, "Gale", NAMES, network));
      try (var alice = sign.createClient(0, disk, "Gale", NAMES, network);
          var callers = Executors.newVirtualThreadPerTaskExecutor()) {
        assertThrows(
            IllegalStateException.class,
            () -> sign.createClient(0, Store.inMemory(), "Gale", NAMES, network));
        network.loseNext.set(true);
        var update = callers.submit(() -> alice.write("Steve")).get();
        assertFalse(network.loseNext.get());
        assertEquals(new Request(0, 1), update.request());
        assertEquals(update.tag(), bob.readWithTag().tag());
      }

      assertEquals(2, network.routes.size());
      assertEquals("Open", other.read());
      try (var back = sign.reopenClient(0, disk, "Gale", NAMES, network)) {
        assertEquals("Steve", back.read());
        assertEquals(new Request(0, 3), back.write("Shirley").request());
        assertEquals("Shirley", bob.read());
      }
    }
    assertTrue(network.routes.isEmpty());
  }

  @Test
  void aTimeoutAfterSendingDoesNotStartAnotherWrite() throws Exception {
    var network = new Network();
    var sign = Abd.singleWriter("door", 2, 0);
    var disk = Store.inMemory();
    try (var alice = sign.createClient(0, disk, "Gale", NAMES, network)) {
      assertThrows(TimeoutException.class, () -> alice.write("Before", Duration.ZERO));
      assertThrows(IllegalArgumentException.class, () -> alice.write("a".repeat(65537)));
      var lost =
          assertThrows(
              WriteUnknownException.class, () -> alice.write("Steve", Duration.ofMillis(250)));
      assertInstanceOf(TimeoutException.class, lost.getCause());
      assertEquals(0, network.sent.getCount());
      assertThrows(RejectedExecutionException.class, () -> alice.write("Later"));
      assertEquals(2, disk.load().orElseThrow().generation());
    }

    try (var back = sign.reopenClient(0, disk, "Gale", NAMES, network);
        var other = sign.createClient(1, Store.inMemory(), "Gale", NAMES, network)) {
      assertEquals("Steve", other.read());
      assertEquals(new Request(0, 2), back.write("Later").request());
    }
  }

  private static final class SlowDisk extends Store {
    final Store disk = Store.inMemory();
    final CountDownLatch saving = new CountDownLatch(1);
    final CountDownLatch resume = new CountDownLatch(1);

    @Override
    public Optional<Image> load() throws IOException {
      return disk.load();
    }

    @Override
    public void save(Image image) throws IOException {
      if (image.generation() == 2) {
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
      disk.save(image);
    }
  }

  @Test
  void withdrawAQueuedWriteWhileTheOwnerIsSavingForSomeoneElse() throws Exception {
    var network = new Network();
    var sign = Abd.multiWriter("doors", 2);
    var slow = new SlowDisk();
    try (var alice = sign.createClient(0, Store.inMemory(), "Gale", NAMES, network);
        var bob = sign.createClient(1, slow, "Gale", NAMES, network);
        var callers = Executors.newVirtualThreadPerTaskExecutor()) {
      var update = callers.submit(() -> alice.write("Steve"));
      try {
        assertTrue(slow.saving.await(3, TimeUnit.SECONDS));
        assertThrows(TimeoutException.class, () -> bob.write("Late", Duration.ofMillis(30)));
        assertFalse(update.isDone());
      } finally {
        slow.resume.countDown();
      }
      assertEquals(new Tag(1, 0), update.get().tag());
      var reading = bob.readWithTag();
      assertEquals("Steve", reading.value());
      assertEquals(new Request(1, 1), reading.request());
    }
  }

  @Test
  void interruptAWriterDuringTheSaveAndRecoverItsName() throws Exception {
    var network = new Network();
    var sign = Abd.singleWriter("only", 1, 0);
    var disk = new SlowDisk();
    var caller = new CompletableFuture<Thread>();
    try (var alice = sign.createClient(0, disk, "Gale", NAMES, network);
        var callers = Executors.newVirtualThreadPerTaskExecutor()) {
      var update =
          callers.submit(() -> {
            caller.complete(Thread.currentThread());
            assertThrows(InterruptedWriteException.class, () -> alice.write("Steve"));
            return Thread.currentThread().isInterrupted();
          });
      try {
        assertTrue(disk.saving.await(3, TimeUnit.SECONDS));
        caller.get().interrupt();
        assertTrue(update.get());
        assertThrows(RejectedExecutionException.class, alice::read);
      } finally {
        disk.resume.countDown();
      }
    }

    try (var back = sign.reopenClient(0, disk, "Gale", NAMES, network)) {
      assertEquals("Steve", back.read());
    }
  }

  @Test
  void aFailedSaveCanLeaveTheNewNameOnDisk() throws Exception {
    var network = new Network();
    var sign = Abd.singleWriter("till", 1, 0);
    var disk = Store.inMemory();
    var failing =
        new Store() {
          @Override
          public Optional<Image> load() throws IOException {
            return disk.load();
          }

          @Override
          public void save(Image image) throws IOException {
            disk.save(image);
            if (image.generation() > 1) {
              throw new IOException("Lost disk reply");
            }
          }
        };

    try (var alice = sign.createClient(0, failing, "Gale", NAMES, network)) {
      var lost = assertThrows(WriteUnknownException.class, () -> alice.write("Steve"));
      assertEquals(
          "Lost disk reply", assertInstanceOf(IOException.class, lost.getCause()).getMessage());
      assertThrows(IllegalStateException.class, alice::read);
    }
    assertTrue(network.routes.isEmpty());
    try (var back = sign.reopenClient(0, disk, "Gale", NAMES, network)) {
      assertEquals("Steve", back.read());
    }
  }

  @Test
  void closeWakesACallerWaitingForASecondDoor() throws Exception {
    var network = new Network();
    var sign = Abd.singleWriter("two", 2, 0);
    var alice = sign.createClient(0, Store.inMemory(), "Gale", NAMES, network);
    try (var callers = Executors.newVirtualThreadPerTaskExecutor()) {
      var update =
          callers.submit(
              () -> assertThrows(WriteUnknownException.class, () -> alice.write("Steve")));
      assertTrue(network.sent.await(3, TimeUnit.SECONDS));
      alice.close();
      assertInstanceOf(IOException.class, update.get().getCause());
      assertThrows(IllegalStateException.class, alice::read);
    } finally {
      alice.close();
    }
    assertTrue(network.routes.isEmpty());
  }
}
