package org.quorumkit.registry;

import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;

import java.nio.ByteBuffer;
import java.nio.file.Files;
import java.nio.file.Path;
import java.time.Duration;
import java.util.ArrayList;
import java.util.List;
import java.util.OptionalInt;
import java.util.concurrent.Executors;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.machine.Transition;
import org.quorumkit.paxos.CheckpointCopy;
import org.quorumkit.paxos.Journal;
import org.quorumkit.paxos.Paxos;
import org.quorumkit.paxos.PaxosGroup;
import org.quorumkit.paxos.VotingSets;
import org.quorumkit.raft.CommitPosition;
import org.quorumkit.raft.Raft;

/// Bob's reply for request 41 goes missing. He retries after a second fee and a restart. The book
/// uses the same fees/1 bytes as the C++ checkpoint example. Each peer owns its own log. Only
/// commands, saved results and application state are common to the two runs.
@NullMarked
class TillRecoveryTest {
  private static final Duration WAIT = Duration.ofSeconds(5);
  private static final Fee FIRST = new Fee(41, 7);
  private static final Fee NEXT = new Fee(42, 2);
  private static final Fee CONFLICT = new Fee(41, 8);

  private record Fee(int request, int amount) {
    Fee {
      if (request < 0 || request > 255 || amount < 0 || amount > 255) {
        throw new IllegalArgumentException("Expected an unsigned byte");
      }
    }

    byte[] encode() {
      return new byte[] {(byte) request, (byte) amount};
    }

    static Fee decode(byte[] bytes) {
      if (bytes.length != 2) {
        throw new IllegalArgumentException("Expected one request and one amount");
      }
      return new Fee(Byte.toUnsignedInt(bytes[0]), Byte.toUnsignedInt(bytes[1]));
    }
  }

  private record Row(Fee fee, int answer) {}

  private record Book(List<Row> rows) {
    private static final Book EMPTY = new Book(List.of());

    int total() {
      return rows.isEmpty() ? 0 : rows.getLast().answer();
    }

    Transition<Book, OptionalInt> charge(Fee fee) {
      for (var row : rows) {
        if (row.fee().request() == fee.request()) {
          var reply = row.fee().equals(fee) ? OptionalInt.of(row.answer()) : OptionalInt.empty();
          return new Transition<>(this, reply);
        }
      }

      int next = total() + fee.amount();
      if (next > 255) {
        return new Transition<>(this, OptionalInt.empty());
      }
      var copy = new ArrayList<>(rows);
      copy.add(new Row(fee, next));
      return new Transition<>(new Book(List.copyOf(copy)), OptionalInt.of(next));
    }

    byte[] save() {
      var bytes = ByteBuffer.allocate(3 * rows.size());
      for (var row : rows) {
        bytes.put(row.fee().encode()).put((byte) row.answer());
      }
      return bytes.array();
    }

    static Book restore(byte[] bytes) {
      if (bytes.length % 3 != 0 || bytes.length > 3 * 256) {
        throw new IllegalArgumentException("Invalid fee book length");
      }

      // Check all saved answers before returning a candidate. The owner
      // can serve the first answer long after the total changes.
      var rows = new ArrayList<Row>();
      var seen = new boolean[256];
      var input = ByteBuffer.wrap(bytes);
      while (input.hasRemaining()) {
        var fee = new Fee(Byte.toUnsignedInt(input.get()), Byte.toUnsignedInt(input.get()));
        int answer = Byte.toUnsignedInt(input.get());
        int previous = rows.isEmpty() ? 0 : rows.getLast().answer();
        if (seen[fee.request()] || answer != previous + fee.amount()) {
          throw new IllegalArgumentException("Invalid saved fee");
        }
        seen[fee.request()] = true;
        rows.add(new Row(fee, answer));
      }
      return new Book(List.copyOf(rows));
    }
  }

  private static final StateMachine<Book, Fee, OptionalInt> FEES =
      StateMachine.returningCustomResult(
              Book.EMPTY, Codec.of(Fee::encode, Fee::decode), Book::charge)
          .snapshotsWith("fees/1", Codec.of(Book::save, Book::restore));

  @Test
  void raftRestoresSevenAndReplaysTwo(@TempDir Path directory) throws InterruptedException {
    var local = Raft.group("fees").localPeer("a").directory(directory);
    CommitPosition last;
    try (var a = local.bootstrap("a").open(FEES)) {
      a.awaitLeadership(WAIT).submit(FIRST); // Discard the reply.
      a.saveSnapshot();
      last = a.submitWithPosition(NEXT).position();
      assertEquals(3, last.index());
    }

    try (var a = local.open(FEES)) {
      assertEquals(7, a.readLocal().total());
      assertEquals(9, a.readAtLeast(last, WAIT).total());
      assertEquals(OptionalInt.of(7), a.submit(FIRST));
      assertEquals(OptionalInt.empty(), a.submit(CONFLICT));
      check(a.readWithQuorum());
    }
  }

  @Test
  void paxosRestoresSevenAndReplaysTwo(@TempDir Path directory) throws Exception {
    var group = Paxos.majority("fees", 1).withCheckpoints("fees/1");
    var disk = Journal.directory(directory);
    try (var a = group.createClient(0, disk, FEES, new RegistryNetwork())) {
      a.submit(FIRST); // Discard the reply.
      assertEquals(1, a.saveCheckpoint(WAIT).cut());
      assertEquals(OptionalInt.of(9), a.submit(NEXT));
    }

    try (var a = group.reopenClient(0, disk, FEES, new RegistryNetwork())) {
      assertEquals(1, a.progress().status().cut());
      assertEquals(OptionalInt.of(7), a.submit(FIRST));
      assertEquals(OptionalInt.empty(), a.submit(CONFLICT));
      check(a.readWithQuorum());
    }
  }

  @Test
  void twoOfflineReaders(@TempDir Path directory) throws Exception {
    var counts = Paxos.majority("fees", 1).withCheckpoints("fees/1");
    var named = new VotingSets("fees", 1, List.of(1L), List.of(1L)).withCheckpoints("fees/1");
    exchange(directory, counts, named, "fees");
    exchange(directory, named, counts, "fees-sets");
  }

  private static void exchange(Path directory, PaxosGroup group, PaxosGroup different, String mode)
      throws Exception {
    var instance = "district-2026";
    CheckpointCopy first;
    byte[] later;
    try (var a = group.create(0, Journal.memory(), FEES)) {
      a.prepare();
      a.submit(FIRST);
      assertEquals(1, a.saveCheckpoint());
      first = a.pinCheckpoint(1).orElseThrow();
      a.submit(NEXT);
      assertEquals(2, a.saveCheckpoint());
      try (var current = a.pinCheckpoint(2).orElseThrow()) {
        later = current.encode(instance, 1);
      }
    }

    // The worker has no access to the voter. Its copy still names slot 1.
    try (first;
        var worker = Executors.newSingleThreadExecutor()) {
      var job = worker.submit(() -> first.encode(instance, 1));
      Files.write(directory.resolve("first"), job.get());
      assertEquals(1, first.cut());
    }
    assertThrows(IllegalStateException.class, () -> first.encode(instance, 1));

    var program = System.getProperty("quorumkit.paxos.exchange");
    if (program == null) {
      throw new IllegalStateException("Missing Paxos reader");
    }
    var process =
        new ProcessBuilder(program, mode).directory(directory.toFile()).inheritIO().start();
    assertEquals(0, process.waitFor());
    var bytes = Files.readAllBytes(directory.resolve("second"));
    assertArrayEquals(later, bytes);

    if (Boolean.getBoolean("quorumkit.backup")) {
      var worker = System.getProperty("quorumkit.paxos.archive");
      if (worker == null) {
        throw new IllegalStateException("Missing checkpoint archive worker");
      }
      // Use both Java records. The worker removes its queue and reads the
      // newest book back from the protected objects and operator receipt.
      Files.write(directory.resolve("second"), later);
      var restored = directory.resolve("offline");
      Files.deleteIfExists(restored);
      var archive =
          new ProcessBuilder(worker, mode).directory(directory.toFile()).inheritIO().start();
      assertEquals(0, archive.waitFor());
      var book = Book.restore(Files.readAllBytes(restored));
      check(book);
      assertEquals(OptionalInt.of(7), book.charge(FIRST).result());
    }

    assertThrows(
        IllegalStateException.class, () -> CheckpointCopy.read(different, instance, bytes, FEES));
    var restored = CheckpointCopy.read(group, instance, bytes, FEES);
    assertEquals(2, restored.cut());
    assertEquals(1, restored.resultsFrom());
    check(restored.state());
    assertEquals(OptionalInt.of(7), restored.state().charge(FIRST).result());
    assertEquals(OptionalInt.empty(), restored.state().charge(CONFLICT).result());
    assertEquals(OptionalInt.of(10), restored.state().charge(new Fee(43, 1)).result());
  }

  private static void check(Book book) {
    assertEquals(9, book.total());
    assertArrayEquals(new byte[] {41, 7, 7, 42, 2, 9}, book.save());
    assertEquals(book, Book.restore(book.save()));
  }

  @Test
  void refuseInconsistentResults() {
    assertThrows(IllegalArgumentException.class, () -> Book.restore(new byte[] {41, 7}));
    assertThrows(IllegalArgumentException.class, () -> Book.restore(new byte[] {41, 7, 6}));
    assertThrows(
        IllegalArgumentException.class, () -> Book.restore(new byte[] {41, 7, 7, 41, 7, 14}));
  }
}
