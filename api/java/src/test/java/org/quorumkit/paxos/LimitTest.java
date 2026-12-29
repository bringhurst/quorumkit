package org.quorumkit.paxos;

import static java.nio.charset.StandardCharsets.UTF_8;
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
import org.quorumkit.registry.RegistryNetwork;

@NullMarked
class LimitTest {
  private static final StateMachine<String, String, String> NAMES =
      StateMachine.returningNewState("Moon", Codec.utf8(), (before, name) -> name);

  // Start one ballot or slot from exhaustion. Write the base independently of the driver.
  private static Journal.Storage base(long promise, long cut, boolean lastVote) throws IOException {
    var record = ByteBuffer.allocate(160);
    record.putInt(10).put("PaxosDisk2".getBytes(UTF_8)).putInt(4).put("moon".getBytes(UTF_8));
    record.putLong(1).putLong(1).putLong(1).putLong(0);

    var format = (cut == 0 ? "" : "name/1").getBytes(UTF_8);
    var state = (cut == 0 ? "" : "Ada").getBytes(UTF_8);
    record.putInt(format.length).put(format).putLong(1).putLong(promise).putLong(cut);
    record.putInt(state.length).put(state).putInt(lastVote ? 1 : 0);
    if (lastVote) {
      record.putLong(65536).putLong(1).put((byte) 1).putInt(0);
    }

    record.putInt(record.position());
    var checksum = new Adler32();
    checksum.update(record.array(), 0, record.position());
    record.putLong(checksum.getValue());

    var disk = Journal.memory();
    disk.save(new Journal.Cursor(1, 1, 0), Arrays.copyOf(record.array(), record.position()));
    return disk;
  }

  @Test
  void aManagedRefusalLeavesTheCashierOpen() throws IOException {
    var network = new RegistryNetwork();

    for (var limit : Limit.values()) {
      var disk =
          limit == Limit.BALLOTS
              ? base(-1L, 0, /* lastVote= */ false)
              : base(1, 0, /* lastVote= */ true);

      try (var peer = Paxos.majority("moon", 1).reopenClient(0, disk, NAMES, network)) {
        assertEquals(limit, assertThrows(LimitException.class, () -> peer.submit("Steve")).limit());
        assertEquals(limit, assertThrows(LimitException.class, peer::readWithQuorum).limit());
      }
    }
  }

  @Test
  void spendTheLastBallotAndKeepSelling() throws IOException {
    var disk = base(-2L, 0, /* lastVote= */ false);

    try (var peer = Paxos.majority("moon", 1).reopen(0, disk, NAMES)) {
      peer.prepare();
      assertEquals("18446744073709551615", Long.toUnsignedString(peer.status().ballot()));
      var before = disk.load().orElseThrow();
      assertEquals(Limit.BALLOTS, assertThrows(LimitException.class, peer::prepare).limit());
      assertEquals(before, disk.load().orElseThrow());
      assertEquals("Steve", peer.submit("Steve").applied().getFirst().result());
    }
  }

  @Test
  void theLastSlotFitsOnAReadTicket() throws IOException {
    var shop = Paxos.majority("moon", 1).withCheckpoints("name/1");
    var names = NAMES.snapshotsWith(Codec.utf8());
    var disk = base(4, Long.MAX_VALUE - 2, /* lastVote= */ false);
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
    var outside = base(4, Long.MIN_VALUE, /* lastVote= */ false);
    assertThrows(IllegalStateException.class, () -> shop.reopen(0, outside, names));
  }

  @Test
  void aFullLogCanStillServeTheLastOrder() throws IOException {
    var disk = base(1, 0, /* lastVote= */ true);

    try (var peer = Paxos.majority("moon", 1).reopen(0, disk, NAMES)) {
      assertEquals(65536, peer.prepare().applied().getFirst().slot());
      var before = disk.load().orElseThrow();
      var refused = assertThrows(LimitException.class, () -> peer.submit("Steve"));
      assertEquals(Limit.SLOTS, refused.limit());
      assertEquals(before, disk.load().orElseThrow());
      assertEquals(65536, peer.status().delivered());
      assertEquals("", peer.readLocal());
    }
  }
}
