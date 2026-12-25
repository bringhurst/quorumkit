package org.quorumkit.paxos;

import static java.nio.charset.StandardCharsets.UTF_8;
import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.util.Arrays;
import java.util.zip.Adler32;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.paxos.LimitException.Limit;
import org.quorumkit.shop.ShopNetwork;

@NullMarked
class LimitTest {
  private static final StateMachine<String, String, String> NAMES =
      StateMachine.returningNewState("Moon", Codec.utf8(), (before, name) -> name);

  // PaxosDisk1 for a single voter. Write the last vote directly to avoid 65,536 full rewrites.
  private static void header(ByteBuffer record, long promise, int votes) {
    record.putInt(10).put("PaxosDisk1".getBytes(UTF_8)).putInt(4).put("moon".getBytes(UTF_8));
    record.putLong(1).putLong(1).putLong(1).putLong(0);
    record.putLong(promise).putInt(votes);
  }

  @Test
  void aManagedRefusalLeavesTheCashierOpen() throws IOException {
    var network = new ShopNetwork();

    for (var limit : Limit.values()) {
      var disk = Store.memory();
      if (limit == Limit.BALLOTS) {
        var record = ByteBuffer.allocate(66);
        header(record, -1L, 0);
        disk.save(record.array());
      } else {
        var record = ByteBuffer.allocate(66 + 21);
        header(record, 1, 1);
        record.putLong(65536).putLong(1).put((byte) 1).putInt(0);
        disk.save(record.array());
      }

      try (var peer = Paxos.majority("moon", 1).reopenClient(0, disk, NAMES, network)) {
        assertEquals(limit, assertThrows(LimitException.class, () -> peer.submit("Steve")).limit());
        assertEquals(limit, assertThrows(LimitException.class, peer::readWithQuorum).limit());
      }
    }
  }

  @Test
  void spendTheLastBallotAndKeepSelling() throws IOException {
    var disk = Store.memory();
    var record = ByteBuffer.allocate(66);
    header(record, -2L, 0);
    disk.save(record.array());
    try (var peer = Paxos.majority("moon", 1).reopen(0, disk, NAMES)) {
      peer.prepare();
      assertEquals("18446744073709551615", Long.toUnsignedString(peer.status().ballot()));
      var before = disk.load().orElseThrow();
      assertEquals(Limit.BALLOTS, assertThrows(LimitException.class, peer::prepare).limit());
      assertArrayEquals(before, disk.load().orElseThrow());
      assertEquals("Steve", peer.submit("Steve").applied().getFirst().result());
    }
  }

  // A saved name with no open votes. Exercise slots too high to reach by running the shop.
  private static Store checkpoint(long cut) throws IOException {
    var record = ByteBuffer.allocate(128);
    record.putInt(10).put("PaxosDisk2".getBytes(UTF_8)).putInt(4).put("moon".getBytes(UTF_8));
    record.putLong(1).putLong(1).putLong(1).putLong(0);
    record.putInt(6).put("name/1".getBytes(UTF_8));
    record.putLong(7).putLong(4).putLong(cut);
    record.putInt(3).put("Ada".getBytes(UTF_8)).putInt(0);

    record.putInt(record.position());
    var checksum = new Adler32();
    checksum.update(record.array(), 0, record.position());
    record.putLong(checksum.getValue());
    var disk = Store.memory();
    disk.save(Arrays.copyOf(record.array(), record.position()));
    return disk;
  }

  @Test
  void theLastSlotFitsOnAReadTicket() throws IOException {
    var shop = Paxos.majority("moon", 1).withCheckpoints("name/1");
    var names = NAMES.snapshotsWith(Codec.utf8());
    var disk = checkpoint(Long.MAX_VALUE - 2);
    try (var peer = shop.reopen(0, disk, names)) {
      assertEquals("Ada", peer.readLocal());
      peer.prepare();
      assertEquals(Long.MAX_VALUE - 1, peer.submit("Bo").submittedSlot());
      var ticket = peer.beginReadBarrier().startedRead().orElseThrow();
      assertEquals(Long.MAX_VALUE, ticket.slot());
      assertEquals("Bo", peer.readThrough(ticket).orElseThrow().state());
      assertEquals(Long.MAX_VALUE, peer.saveCheckpoint());
    }

    try (var back = shop.reopen(0, disk, names)) {
      back.prepare();
      assertEquals(Limit.SLOTS, assertThrows(LimitException.class, back::beginReadBarrier).limit());
      assertEquals(Long.MAX_VALUE, back.status().cut());
      assertEquals("Bo", back.readLocal());
    }
    var outside = checkpoint(Long.MIN_VALUE);
    assertThrows(IllegalStateException.class, () -> shop.reopen(0, outside, names));
  }

  @Test
  void aFullLogCanStillServeTheLastOrder() throws IOException {
    var disk = Store.memory();
    var record = ByteBuffer.allocate(66 + 21);
    header(record, 1, 1);
    record.putLong(65536).putLong(1).put((byte) 1).putInt(0);
    disk.save(record.array());
    try (var peer = Paxos.majority("moon", 1).reopen(0, disk, NAMES)) {
      assertEquals(65536, peer.prepare().applied().getFirst().slot());
      var before = disk.load().orElseThrow();
      var refused = assertThrows(LimitException.class, () -> peer.submit("Steve"));
      assertEquals(Limit.SLOTS, refused.limit());
      assertArrayEquals(before, disk.load().orElseThrow());
      assertEquals(65536, peer.status().delivered());
      assertEquals("", peer.readLocal());
    }
  }
}
