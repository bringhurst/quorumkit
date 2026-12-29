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
import org.quorumkit.registry.Till.Order;
import org.quorumkit.registry.Till.Receipt;
import org.quorumkit.registry.Till.Refusal;

@NullMarked
class TillTest {
  private static final Order ADA = new Order("Ada", 7, "Steve");
  private static final Order BO = new Order("Bo", 7, "Shirley");
  private static final Order CONFLICT = new Order("Ada", 7, "Shirley");
  private static final Receipt ORIGINAL = new Receipt(ADA, 99);

  @Test
  void repeatTheOrderInANewSlotAfterTakeover() throws IOException {
    var drawing = Paxos.majority("drawing", 3);
    try (var group = new Simulation<>(drawing, 42, Till.machine())) {
      group.prepare(0);
      group.drain();
      assertEquals(1, group.submit(0, ADA));
      assertTrue(group.deliverNext());
      assertTrue(group.applied(0).isEmpty());
      group.crash(0);

      group.prepare(2);
      group.drain();
      assertEquals(ORIGINAL, group.applied(2).getFirst().result());
      assertEquals(2, group.submit(2, BO));
      assertEquals(3, group.submit(2, ADA));
      assertEquals(4, group.submit(2, CONFLICT));
      group.drain();
      var receipts = group.applied(2);
      assertEquals(new Receipt(BO, 98), receipts.get(1).result());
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
  void theNextCashierCanFillTheAssignedSlotWithAnotherOrder() throws IOException {
    try (var group = new Simulation<>(Paxos.majority("shop", 3), 42, Till.machine())) {
      group.prepare(0);
      group.drain();
      group.isolate(0);
      assertEquals(1, group.submit(0, ADA));
      group.drain();
      group.prepare(2);
      group.drain();
      assertEquals(1, group.submit(2, BO));
      group.drain();

      group.healNetwork();
      group.retry(2);
      group.drain();
      var winner = group.applied(0).getFirst();
      assertEquals(1, winner.slot());
      assertEquals(new Receipt(BO, 99), winner.result());
      assertEquals(2, group.submit(2, ADA));
      group.drain();
      assertEquals(new Receipt(ADA, 98), group.applied(0).getLast().result());
    }
  }

  @Test
  void recoverAdasReceiptFromACheckpointAndBosSaleFromAVote() throws IOException {
    var shop = Paxos.majority("club", 3).withCheckpoints("till/1");
    try (var group = new Simulation<>(shop, 42, Till.machine())) {
      group.crash(2);
      group.prepare(0);
      group.drain();
      assertEquals(1, group.submit(0, ADA));
      group.drain();
      assertEquals(1, group.saveCheckpoint(0));
      assertEquals(1, group.saveCheckpoint(1));
      assertEquals(2, group.submit(0, BO));
      group.drain();

      group.restart(2);
      group.prepare(2);
      group.drain();
      assertEquals(1, group.status(2).cut());
      assertEquals(2, group.status(2).delivered());
      assertEquals(1, group.applied(2).size());
      assertEquals(new Receipt(BO, 98), group.applied(2).getFirst().result());

      assertEquals(2, group.saveCheckpoint(2));
      group.crash(2);
      group.restart(2);
      assertTrue(group.applied(2).isEmpty());
      assertEquals(98, group.readLocal(2).balance());
      group.prepare(2);
      group.drain();
      assertEquals(3, group.submit(2, ADA));
      assertEquals(4, group.submit(2, CONFLICT));
      group.drain();
      assertEquals(ORIGINAL, group.applied(2).getFirst().result());
      assertEquals(Refusal.NUMBER_IN_USE, group.applied(2).getLast().result());
      assertEquals(98, group.readLocal(2).balance());
    }
  }

  @Test
  void aRaftSnapshotRemembersTheBalanceOnAdasReceipt(@TempDir Path home)
      throws InterruptedException {
    var shop = Raft.group("drawing").localPeer("A").directory(home);
    var wait = Duration.ofSeconds(5);
    try (var peer = shop.bootstrap("A").open(Till.machine())) {
      assertEquals(ORIGINAL, peer.awaitLeadership(wait).submit(ADA));
      peer.saveSnapshot();
      assertEquals(new Receipt(BO, 98), peer.submit(BO));
    }

    try (var peer = shop.open(Till.machine())) {
      assertEquals(ORIGINAL, peer.awaitLeadership(wait).submit(ADA));
      assertEquals(Refusal.NUMBER_IN_USE, peer.submit(CONFLICT));
      assertEquals(98, peer.readWithQuorum().balance());
    }
  }

  @Test
  void evenTheLastDollarCanBeSpentOnlyOnce() throws IOException {
    var till = Till.machine();
    var snapshots = till.snapshots().orElseThrow();
    byte[] image;
    try (var peer = Paxos.majority("club", 1).create(0, Journal.memory(), till)) {
      peer.prepare();
      for (int i = 1; i <= 100; i++) {
        var order = new Order("Ada", i, "星");
        var sale = peer.submit(order).applied().getFirst();
        assertEquals(new Receipt(order, 100 - i), sale.result());
      }
      image = snapshots.encode(peer.readLocal());
    }

    var back = snapshots.decode(image);
    assertArrayEquals(image, snapshots.encode(back));
    var first = new Order("Ada", 1, "星");
    assertEquals(new Receipt(first, 99), till.apply(back, first).result());
    assertEquals(Refusal.NUMBER_IN_USE, till.apply(back, ADA).result());
    assertEquals(Refusal.OUT_OF_CREDIT, till.apply(back, BO).result());
    assertEquals(0, back.balance());

    image[image.length - 1] = 1;
    assertThrows(IllegalArgumentException.class, () -> snapshots.decode(image));
  }

  @Test
  void checkTheStoredOrderBeforeApplyingIt() {
    var commands = Till.machine().commands();
    var name = "星".repeat(85);
    var order = new Order(name, Long.MAX_VALUE, name);
    var bytes = commands.encode(order);
    assertEquals(521, bytes.length);
    assertEquals(order, commands.decode(bytes));
    assertThrows(IllegalArgumentException.class, () -> new Order(name, 0, name));
    assertThrows(IllegalArgumentException.class, () -> new Order(name, 1, name + "!"));
    assertThrows(IllegalArgumentException.class, () -> commands.decode(Arrays.copyOf(bytes, 522)));
    bytes[bytes.length - 1] = -1;
    assertThrows(IllegalArgumentException.class, () -> commands.decode(bytes));
    bytes[0] = 2;
    assertThrows(IllegalArgumentException.class, () -> commands.decode(bytes));
  }
}
