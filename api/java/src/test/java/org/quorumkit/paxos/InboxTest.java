package org.quorumkit.paxos;

import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertNull;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.io.IOException;
import java.time.Duration;
import java.util.Arrays;
import java.util.List;
import java.util.concurrent.atomic.AtomicLong;
import java.util.function.Function;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;

@NullMarked
class InboxTest {
  private static final StateMachine<Long, Long, Long> TILL =
      StateMachine.returningNewState(0L, Codec.int64(), Long::sum).snapshotsWith(Codec.int64());

  private static Inbox.Packet next(Inbox inbox) {
    var packet = inbox.poll();
    if (packet == null) {
      throw new AssertionError("Missing packet");
    }
    return packet;
  }

  @Test
  void oneVoterCanFillOnlyItsShareOfEachQueue() throws IOException {
    var shop = Paxos.majority("月", 64);
    var now = new AtomicLong(100);
    var inbox = new Inbox(shop, now::get);
    try (var peer = shop.create(63, Journal.memory(), TILL)) {
      var prepare = peer.prepare().outgoing().getFirst().bytes();
      var order = new byte[] {1, 2};
      for (int i = 0; i < 512; i++) {
        assertTrue(inbox.offer(63, order));
      }
      assertFalse(inbox.offer(63, order));
      now.set(115);
      assertFalse(inbox.offer(63, order));
      assertTrue(inbox.offer(1, order));
      order[0] = 0;

      assertTrue(inbox.offer(63, prepare));
      assertTrue(inbox.offer(63, prepare));
      assertFalse(inbox.offer(63, prepare));
      assertTrue(inbox.offer(1, prepare));
      var full = inbox.status();
      assertEquals(513, full.slots().packets());
      assertEquals(1026, full.slots().bytes());
      assertEquals(2, full.slots().refused());
      assertEquals(3, full.recovery().packets());
      assertEquals(1, full.recovery().refused());

      now.set(130);
      assertArrayEquals(prepare, next(inbox).bytes);
      assertTrue(inbox.status().slots().lastResume().isEmpty());
      assertEquals(Duration.ofNanos(15), inbox.status().recovery().lastResume().orElseThrow());
      now.set(135);
      assertArrayEquals(new byte[] {1, 2}, next(inbox).bytes);
      assertArrayEquals(prepare, next(inbox).bytes);
      assertEquals(Duration.ofNanos(35), inbox.status().slots().lastResume().orElseThrow());
      assertTrue(inbox.offer(63, order));
      assertTrue(inbox.offer(63, prepare));

      inbox.clear();
      assertNull(inbox.poll());
      assertEquals(0, inbox.status().slots().bytes());
      assertEquals(1026, inbox.status().slots().peakBytes());
      assertEquals(3, inbox.status().recovery().peakPackets());
    }
  }

  @Test
  void bothQueuesStopAtTheirByteLimits() throws IOException {
    var shop = Paxos.majority("moon", 64);
    var inbox = new Inbox(shop, System::nanoTime);
    // Pad packets to fill the queues. The driver will reject the padding on delivery.
    var order = new byte[1024 * 1024];
    Arrays.fill(order, (byte) 2);
    for (int i = 0; i < 16; i++) {
      assertTrue(inbox.offer(1, order));
    }
    assertFalse(inbox.offer(2, new byte[] {1}));

    try (var a = shop.create(0, Journal.memory(), TILL)) {
      var prepare = a.prepare().outgoing().getFirst().bytes();
      var recovery = Arrays.copyOf(prepare, shop.packetLimit() / 63);
      for (int sender = 1; sender <= 63; sender++) {
        assertTrue(inbox.offer(sender, recovery));
      }
      assertFalse(inbox.offer(1, recovery));
      assertEquals(63 * recovery.length, inbox.status().recovery().peakBytes());
      assertEquals(16 * order.length, inbox.status().slots().peakBytes());
      assertEquals(1, inbox.status().recovery().refused());
      assertEquals(1, inbox.status().slots().refused());
    }
  }

  @Test
  void aWindowOfRepliesFitsFromEveryOtherVoter() {
    var inbox = new Inbox(Paxos.majority("moon", 64), System::nanoTime);
    for (int sender = 1; sender <= 63; sender++) {
      for (int i = 0; i < 256; i++) {
        assertTrue(inbox.offer(sender, new byte[0]));
      }
    }
    assertFalse(inbox.offer(1, new byte[0]));
    assertEquals(63 * 256, inbox.status().slots().packets());
    assertEquals(1, next(inbox).sender);
    assertTrue(inbox.offer(1, new byte[0]));
  }

  @Test
  void followOneCheckpointThroughBothQueues() throws IOException {
    followCheckpoint(Paxos.majority("月", 2));
    followCheckpoint(new VotingSets("月", 2, List.of(3L), List.of(3L)));
  }

  private static void followCheckpoint(PaxosGroup group) throws IOException {
    var shop = group.withCheckpoints("売上/1");
    var inbox = new Inbox(shop, System::nanoTime);
    try (var a = shop.create(0, Journal.memory(), TILL);
        var b = shop.create(1, Journal.memory(), TILL)) {
      var promise = b.receive(0, deliver(inbox, 0, a.prepare(), InboxStatus::recovery));
      a.receive(1, deliver(inbox, 1, promise, InboxStatus::recovery));

      var vote = b.receive(0, deliver(inbox, 0, a.submit(1L), InboxStatus::slots));
      var decision = a.receive(1, deliver(inbox, 1, vote, InboxStatus::slots));
      var heard = b.receive(0, deliver(inbox, 0, decision, InboxStatus::slots));
      a.receive(1, deliver(inbox, 1, heard, InboxStatus::slots));
      assertEquals(1, a.saveCheckpoint());

      var offer = a.receive(1, deliver(inbox, 1, b.prepare(), InboxStatus::recovery));
      var request = b.receive(0, deliver(inbox, 0, offer, InboxStatus::recovery));
      var page = a.receive(1, deliver(inbox, 1, request, InboxStatus::recovery));
      b.receive(0, deliver(inbox, 0, page, InboxStatus::recovery));
      assertEquals(1, b.status().cut());
    }
  }

  private static byte[] deliver(
      Inbox inbox,
      int sender,
      Step<Long, Long> step,
      Function<InboxStatus, InboxStatus.Queue> expected) {
    var packet = step.outgoing().getFirst().bytes();
    assertTrue(inbox.offer(sender, packet));
    assertEquals(1, expected.apply(inbox.status()).packets());
    return next(inbox).bytes;
  }
}
