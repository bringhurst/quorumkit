package org.quorumkit.paxos;

import static java.nio.charset.StandardCharsets.UTF_8;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.time.Duration;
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
      StateMachine.returningNewState("Gale", Codec.utf8(), (before, name) -> name);

  // Start one ballot or slot from exhaustion. Build the base without the driver.
  private static Journal.Storage base(long promise, long cut, boolean lastVote) throws IOException {
    var record = ByteBuffer.allocate(160);
    record.putInt(10).put("PaxosDisk2".getBytes(UTF_8)).putInt(4).put("file".getBytes(UTF_8));
    record.putLong(1).putLong(1).putLong(1).putLong(0);

    var format = (cut == 0 ? "" : "name/1").getBytes(UTF_8);
    var state = (cut == 0 ? "" : "Alice").getBytes(UTF_8);
    record.putInt(format.length).put(format).putLong(1).putLong(promise).putLong(cut);
    record.putInt(state.length).put(state).putInt(lastVote ? 1 : 0);
    if (lastVote) {
      record.putLong(cut + 65536).putLong(1).put((byte) 1).putInt(0);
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
  void aManagedRefusalLeavesTheVoterOpen() throws IOException {
    var network = new RegistryNetwork();

    for (var limit : Limit.values()) {
      var disk =
          limit == Limit.BALLOTS
              ? base(-1L, 0, /* lastVote= */ false)
              : base(1, 0, /* lastVote= */ true);

      try (var peer = Paxos.majority("file", 1).reopenClient(0, disk, NAMES, network)) {
        assertEquals(limit, assertThrows(LimitException.class, () -> peer.submit("Steve")).limit());
        assertEquals(limit, assertThrows(LimitException.class, peer::readWithQuorum).limit());
      }
    }
  }

  @Test
  void aManagedCheckpointFreesTheNextSlot() throws Exception {
    var network = new RegistryNetwork();
    var disk = base(1, 1, /* lastVote= */ true);
    var group = Paxos.majority("file", 1).withCheckpoints("name/1");
    var names = NAMES.snapshotsWith("name/1", Codec.utf8());
    var wait = Duration.ofSeconds(10);

    try (var client = group.reopenClient(0, disk, names, network)) {
      // The last saved vote fills the new ballot with holes. Even a read
      // would need one more slot. A local save can still run.
      assertEquals(
          Limit.SLOTS,
          assertThrows(LimitException.class, () -> client.submit("Bob", wait)).limit());
      assertEquals(0, client.progress().status().headroom().orElseThrow());
      assertEquals(new Client.Checkpoint(65537, /* advanced= */ true), client.saveCheckpoint(wait));
      assertEquals(
          new Client.Checkpoint(65537, /* advanced= */ false), client.saveCheckpoint(wait));
      assertEquals(65536, client.progress().status().headroom().orElseThrow());
      assertEquals("Bob", client.submit("Bob"));
      assertEquals(65538, client.progress().status().delivered());
    }

    try (var back = group.reopenClient(0, disk, names, network)) {
      assertEquals(65537, back.progress().status().cut());
      assertEquals("Bob", back.readWithQuorum());
    }
  }

  @Test
  void spendTheLastBallotAndKeepVoting() throws IOException {
    var disk = base(-2L, 0, /* lastVote= */ false);

    try (var peer = Paxos.majority("file", 1).reopen(0, disk, NAMES)) {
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
    var group = Paxos.majority("file", 1).withCheckpoints("name/1");
    var names = NAMES.snapshotsWith("name/1", Codec.utf8());
    var disk = base(4, Long.MAX_VALUE - 2, /* lastVote= */ false);
    try (var peer = group.reopen(0, disk, names)) {
      assertEquals("Alice", peer.readLocal());
      peer.prepare();
      assertEquals(2, peer.status().headroom().orElseThrow());
      assertEquals(Long.MAX_VALUE - 1, peer.submit("Bob").submittedSlot());
      assertEquals(1, peer.status().headroom().orElseThrow());
      var ticket = peer.beginReadBarrier().startedRead().orElseThrow();
      assertEquals(Long.MAX_VALUE, ticket.slot());
      assertEquals("Bob", peer.readThrough(ticket).orElseThrow().state());
      assertEquals(0, peer.status().headroom().orElseThrow());
      assertEquals(Long.MAX_VALUE, peer.saveCheckpoint());
      assertEquals(0, peer.status().headroom().orElseThrow());
    }

    try (var back = group.reopen(0, disk, names)) {
      back.prepare();
      assertEquals(Limit.SLOTS, assertThrows(LimitException.class, back::beginReadBarrier).limit());
      assertEquals(Long.MAX_VALUE, back.status().cut());
      assertEquals("Bob", back.readLocal());
    }
    var outside = base(4, Long.MIN_VALUE, /* lastVote= */ false);
    assertThrows(IllegalStateException.class, () -> group.reopen(0, outside, names));
  }

  @Test
  void issuedCommandsAndMarkersCountBeforeDelivery() throws IOException {
    var group = Paxos.majority("file", 3);
    try (var desks = new Simulation<>(group, 42, NAMES)) {
      desks.prepare(0);
      desks.drain();
      assertEquals(65536, desks.status(0).headroom().orElseThrow());

      // Hold every packet. Neither the write nor the read has a quorum yet.
      desks.submit(0, "Steve");
      desks.beginReadBarrier(0);
      var waiting = desks.status(0);
      assertEquals(0, waiting.delivered());
      assertEquals(2, waiting.issued().orElseThrow());
      assertEquals(65534, waiting.headroom().orElseThrow());
      desks.drain();
      assertEquals(2, desks.status(0).delivered());
      assertEquals(waiting.headroom(), desks.status(0).headroom());
    }
  }

  @Test
  void aFullLogCanStillServeTheLastCommand() throws IOException {
    var disk = base(1, 0, /* lastVote= */ true);

    try (var peer = Paxos.majority("file", 1).reopen(0, disk, NAMES)) {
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
