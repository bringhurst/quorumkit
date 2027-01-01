package org.quorumkit.registry;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.time.Duration;
import java.util.Optional;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.Executors;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Timeout;
import org.junit.jupiter.api.io.TempDir;
import org.junit.jupiter.params.ParameterizedTest;
import org.junit.jupiter.params.provider.ValueSource;
import org.quorumkit.abd.Abd;
import org.quorumkit.abd.FileStore;
import org.quorumkit.abd.Store;
import org.quorumkit.coordination.Coordination;
import org.quorumkit.coordination.Node;
import org.quorumkit.coordination.Session;
import org.quorumkit.coordination.Tree;
import org.quorumkit.machine.Codec;
import org.quorumkit.raft.Raft;
import org.quorumkit.registry.Checkout.Deadline;
import org.quorumkit.registry.Checkout.Ticket;
import org.quorumkit.registry.Till.Receipt;
import org.quorumkit.registry.Till.Request;

/// Can Alice tell from her fee alone whether the printer took her job? Hold the board's next save
/// until the cashier has charged her and the printer has lost contact. Recover each disk
/// separately.
@NullMarked
@Timeout(30)
class CheckoutRecoveryTest {
  private static final Duration WAIT = Duration.ofSeconds(10);
  private static final Abd BOARD = Abd.singleWriter("board", 1, 0);
  private static final Request COPY = new Request("Alice", 7, "Steve");
  private static final Receipt PAID = new Receipt(COPY, 99);

  private static final class Delayed extends Store {
    private final FileStore disk;
    private final AtomicBoolean hold = new AtomicBoolean();
    private final CountDownLatch arrived = new CountDownLatch(1);
    private final CountDownLatch resume = new CountDownLatch(1);

    Delayed(FileStore disk) {
      this.disk = disk;
    }

    @Override
    public Optional<Image> load() throws IOException {
      return disk.load();
    }

    @Override
    public void save(Image next) throws IOException {
      if (hold.getAndSet(false)) {
        arrived.countDown();
        try {
          if (!resume.await(WAIT.toMillis(), TimeUnit.MILLISECONDS)) {
            throw new IOException("Board still waiting for the printer");
          }
        } catch (InterruptedException interrupted) {
          Thread.currentThread().interrupt();
          throw new IOException(interrupted);
        }
      }
      disk.save(next);
    }
  }

  // Creating a durable spool entry is the complete effect here. The
  // directory belongs to this fee book, applicant and request number.
  private static final class Spool implements Checkout.Printer {
    private final Node<String> job;
    private int issued;

    Spool(Session session) {
      job = session.node("/fees-Alice-7", Codec.utf8());
    }

    @Override
    public void printOnce(String group, Receipt receipt, Duration time)
        throws InterruptedException {
      assertEquals("fees", group);
      assertEquals(PAID, receipt);
      assertTrue(time.isPositive());
      var previous = job.readIfPresent();
      if (previous.isPresent()) {
        assertEquals("Steve 99", previous.orElseThrow().value());
        return;
      }
      ++issued;
      assertTrue(job.create(receipt.request().name() + " " + receipt.balance()));
    }
  }

  @ParameterizedTest(name = "printer accepted the first call: {0}")
  @ValueSource(booleans = {false, true})
  void checkTheSpoolBeforePrintingAgain(boolean accepted, @TempDir Path root) throws Exception {
    var directory = Files.createDirectory(root.resolve("sign"));
    var fees = Raft.group("fees").localPeer("a").directory(root.resolve("book"));
    var printer = Raft.group("printer").localPeer("p").directory(root.resolve("tray"));
    Request saved;
    try (var book = fees.bootstrap("a").open(Till.machine());
        var tray = printer.bootstrap("p").open(Tree.stateMachine());
        var file = new FileStore(directory)) {
      book.awaitLeadership(WAIT);
      tray.awaitLeadership(WAIT);
      var delayed = new Delayed(file);
      try (var board =
              BOARD.createClient(0, delayed, "Steve", Codec.utf8(), new RegistryNetwork());
          var session = Coordination.connect(Coordination.serve(() -> tray, WAIT));
          var client = Executors.newVirtualThreadPerTaskExecutor()) {
        var spool = new Spool(session);
        var checkout =
            new Checkout(
                board::read,
                Cashiers.fees(book),
                (group, receipt, time) -> {
                  if (accepted) {
                    spool.printOnce(group, receipt, time);
                  }
                  throw new IOException("Printer offline");
                });
        var ticket = new Ticket("fees", "Alice", 7);
        saved = checkout.capture(ticket, Deadline.after(WAIT));
        assertEquals(COPY, saved);

        delayed.hold.set(true);
        var update = client.submit(() -> board.write("Shirley", WAIT));
        try {
          assertTrue(delayed.arrived.await(WAIT.toMillis(), TimeUnit.MILLISECONDS));
          var lost =
              assertThrows(IOException.class, () -> checkout.place(ticket, Deadline.after(WAIT)));
          assertEquals("Printer offline", lost.getMessage());
          assertEquals(PAID, ticket.result().orElseThrow());
          assertEquals(accepted ? 1 : 0, spool.issued);
          book.saveSnapshot();
          tray.saveSnapshot();
        } finally {
          delayed.resume.countDown();
        }
        update.get();
      }
    }

    // Only the captured ticket crosses the cashier restart. A quorum
    // read on the fee book cannot say what the board or printer saved.
    try (var book = fees.open(Till.machine());
        var file = new FileStore(directory);
        var board = BOARD.reopenClient(0, file, "Steve", Codec.utf8(), new RegistryNetwork());
        var tray = printer.open(Tree.stateMachine())) {
      assertEquals(99, book.awaitLeadership(WAIT).readWithQuorum().balance());
      assertEquals("Shirley", board.read(WAIT));
      tray.awaitLeadership(WAIT);
      try (var session = Coordination.connect(Coordination.serve(() -> tray, WAIT))) {
        var spool = new Spool(session);
        var original = spool.job.readIfPresent();
        assertEquals(accepted, original.isPresent());
        var checkout =
            new Checkout(
                time -> {
                  throw new AssertionError("Reread the board on retry");
                },
                Cashiers.fees(book),
                spool);
        assertEquals(PAID, checkout.place(new Ticket("fees", saved), Deadline.after(WAIT)));
        assertEquals(accepted ? 0 : 1, spool.issued);
        var printed = spool.job.read();
        assertEquals("Steve 99", printed.value());
        if (accepted) {
          assertEquals(original.orElseThrow(), printed);
        }
        assertEquals(Till.Refusal.NUMBER_IN_USE, book.submit(new Request("Alice", 7, "Shirley")));
        assertEquals(99, book.readWithQuorum().balance());
      }
    }
  }
}
