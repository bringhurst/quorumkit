package org.quorumkit.registry;

import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.io.IOException;
import java.nio.file.Path;
import java.time.Duration;
import java.util.Arrays;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;
import org.quorumkit.paxos.Journal;
import org.quorumkit.paxos.Paxos;
import org.quorumkit.paxos.Simulation;
import org.quorumkit.raft.Raft;
import org.quorumkit.registry.Till.Receipt;
import org.quorumkit.registry.Till.Refusal;
import org.quorumkit.registry.Till.Request;

@NullMarked
class TillTest {
  private static final Request ALICE = new Request("Alice", 7, "Steve");
  private static final Request BOB = new Request("Bob", 7, "Shirley");
  private static final Request CONFLICT = new Request("Alice", 7, "Shirley");
  private static final Receipt ORIGINAL = new Receipt(ALICE, 99);

  @Test
  void repeatTheRequestInANewSlotAfterTakeover() throws IOException {
    var drawing = Paxos.majority("fees", 3);
    try (var group = new Simulation<>(drawing, 42, Till.machine())) {
      group.prepare(0);
      group.drain();
      assertEquals(1, group.submit(0, ALICE));
      assertTrue(group.deliverNext());
      assertTrue(group.applied(0).isEmpty());
      group.crash(0);

      group.prepare(2);
      group.drain();
      assertEquals(ORIGINAL, group.applied(2).getFirst().result());
      assertEquals(2, group.submit(2, BOB));
      // A retry uses another slot. Its receipt still carries the balance from slot one.
      assertEquals(3, group.submit(2, ALICE));
      assertEquals(4, group.submit(2, CONFLICT));
      group.drain();
      var receipts = group.applied(2);
      assertEquals(new Receipt(BOB, 98), receipts.get(1).result());
      assertEquals(ORIGINAL, receipts.get(2).result());
      assertEquals(Refusal.NUMBER_IN_USE, receipts.get(3).result());

      group.restart(0);
      group.prepare(0);
      group.drain();
      assertEquals(receipts, group.applied(0));
      assertEquals(98, group.readLocal(0).balance());
    }
  }

  @Test
  void theNextCashierCanFillTheAssignedSlotWithAnotherRequest() throws IOException {
    try (var group = new Simulation<>(Paxos.majority("fees", 3), 42, Till.machine())) {
      group.prepare(0);
      group.drain();
      group.isolate(0);
      assertEquals(1, group.submit(0, ALICE));
      group.drain();
      group.prepare(2);
      group.drain();
      assertEquals(1, group.submit(2, BOB));
      group.drain();

      group.healNetwork();
      group.retry(2);
      group.drain();
      var winner = group.applied(0).getFirst();
      assertEquals(1, winner.slot());
      assertEquals(new Receipt(BOB, 99), winner.result());
      assertEquals(2, group.submit(2, ALICE));
      group.drain();
      assertEquals(new Receipt(ALICE, 98), group.applied(0).getLast().result());
    }
  }

  @Test
  void recoverAlicesReceiptFromACheckpointAndBobsFeeFromAVote() throws IOException {
    var groupSpec = Paxos.majority("fees", 3).withCheckpoints("till/1");
    try (var group = new Simulation<>(groupSpec, 42, Till.machine())) {
      group.crash(2);
      group.prepare(0);
      group.drain();
      assertEquals(1, group.submit(0, ALICE));
      group.drain();
      assertEquals(1, group.saveCheckpoint(0));
      assertEquals(1, group.saveCheckpoint(1));
      assertEquals(2, group.submit(0, BOB));
      group.drain();

      group.restart(2);
      group.prepare(2);
      group.drain();
      assertEquals(1, group.status(2).cut());
      assertEquals(2, group.status(2).delivered());
      assertEquals(1, group.applied(2).size());
      assertEquals(new Receipt(BOB, 98), group.applied(2).getFirst().result());

      assertEquals(2, group.saveCheckpoint(2));
      group.crash(2);
      group.restart(2);
      assertTrue(group.applied(2).isEmpty());
      assertEquals(98, group.readLocal(2).balance());
      group.prepare(2);
      group.drain();
      // A retry uses another slot. Its receipt still carries the balance from slot one.
      assertEquals(3, group.submit(2, ALICE));
      assertEquals(4, group.submit(2, CONFLICT));
      group.drain();
      assertEquals(ORIGINAL, group.applied(2).getFirst().result());
      assertEquals(Refusal.NUMBER_IN_USE, group.applied(2).getLast().result());
      assertEquals(98, group.readLocal(2).balance());
    }
  }

  @Test
  void aRaftSnapshotRemembersTheBalanceOnAlicesReceipt(@TempDir Path home)
      throws InterruptedException {
    var groupSpec = Raft.group("fees").localPeer("A").directory(home);
    var wait = Duration.ofSeconds(5);
    try (var peer = groupSpec.bootstrap("A").open(Till.machine())) {
      assertEquals(ORIGINAL, peer.awaitLeadership(wait).submit(ALICE));
      peer.saveSnapshot();
      assertEquals(new Receipt(BOB, 98), peer.submit(BOB));
    }

    try (var peer = groupSpec.open(Till.machine())) {
      assertEquals(ORIGINAL, peer.awaitLeadership(wait).submit(ALICE));
      assertEquals(Refusal.NUMBER_IN_USE, peer.submit(CONFLICT));
      assertEquals(98, peer.readWithQuorum().balance());
    }
  }

  @Test
  void evenTheLastDollarCanBeSpentOnlyOnce() throws IOException {
    var till = Till.machine();
    var snapshots = till.snapshots().orElseThrow();
    byte[] image;
    try (var peer = Paxos.majority("fees", 1).create(0, Journal.memory(), till)) {
      peer.prepare();
      for (int i = 1; i <= 100; i++) {
        var request = new Request("Alice", i, "鵝");
        var charge = peer.submit(request).applied().getFirst();
        assertEquals(new Receipt(request, 100 - i), charge.result());
      }
      image = snapshots.encode(peer.readLocal());
    }

    var back = snapshots.decode(image);
    assertArrayEquals(image, snapshots.encode(back));
    var first = new Request("Alice", 1, "鵝");
    assertEquals(new Receipt(first, 99), till.apply(back, first).result());
    assertEquals(Refusal.NUMBER_IN_USE, till.apply(back, ALICE).result());
    assertEquals(Refusal.OUT_OF_CREDIT, till.apply(back, BOB).result());
    assertEquals(0, back.balance());

    image[image.length - 1] = 1;
    assertThrows(IllegalArgumentException.class, () -> snapshots.decode(image));
  }

  @Test
  void checkTheStoredRequestBeforeApplyingIt() {
    var commands = Till.machine().commands();
    var name = "鵝".repeat(85);
    var request = new Request(name, Long.MAX_VALUE, name);
    var bytes = commands.encode(request);
    assertEquals(521, bytes.length);
    assertEquals(request, commands.decode(bytes));
    assertThrows(IllegalArgumentException.class, () -> new Request(name, 0, name));
    assertThrows(IllegalArgumentException.class, () -> new Request(name, 1, name + "!"));
    assertThrows(IllegalArgumentException.class, () -> commands.decode(Arrays.copyOf(bytes, 522)));
    bytes[bytes.length - 1] = -1;
    assertThrows(IllegalArgumentException.class, () -> commands.decode(bytes));
    bytes[0] = 2;
    assertThrows(IllegalArgumentException.class, () -> commands.decode(bytes));
  }
}
