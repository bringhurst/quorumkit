package org.quorumkit.paxos;

import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.List;
import java.util.Optional;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;

// The till holds seven dollars. Save it and add three. After a crash, which commands should the
// new owner run? Replaying both would put seventeen dollars in the drawer.
@NullMarked
class CheckpointTest {
  private static final Paxos FEES = Paxos.majority("fees", 1).withCheckpoints("sum/1");
  private static final StateMachine<Long, Long, Long> SUM =
      StateMachine.returningNewState(0L, Codec.int64(), Long::sum);
  private static final StateMachine<Long, Long, Long> TILL =
      SUM.snapshotsWith("sum/1", Codec.int64());

  @Test
  void checkTheEnrollmentBeforeDecoding() throws IOException {
    var disk = Journal.memory();
    byte[] record;
    try (var a = FEES.create(0, disk, TILL)) {
      assertTrue(a.pinCheckpoint(0).isEmpty());
      assertThrows(IllegalArgumentException.class, () -> a.pinCheckpoint(-1));
      a.prepare();
      a.submit(7L);
      a.saveCheckpoint();
      assertTrue(a.pinCheckpoint(2).isEmpty());
      try (var copy = a.pinCheckpoint(1).orElseThrow()) {
        assertThrows(IllegalArgumentException.class, () -> copy.encode("", 1));
        assertThrows(IllegalArgumentException.class, () -> copy.encode("west", 0));
        assertThrows(IllegalArgumentException.class, () -> copy.encode("west", 2));
        record = copy.encode("west", 1);
      }
    }
    assertEquals(7, CheckpointCopy.read(FEES, "west", record, TILL).state());
    var never =
        SUM.snapshotsWith(
            "sum/1",
            Codec.of(
                Codec.int64()::encode,
                bytes -> {
                  throw new AssertionError("Decoded a foreign book");
                }));
    assertThrows(
        IllegalStateException.class, () -> CheckpointCopy.read(FEES, "east", record, never));
    assertThrows(
        IllegalArgumentException.class, () -> CheckpointCopy.read(FEES, "west", record, SUM));
    record[record.length - 1] ^= 1;
    assertThrows(
        IllegalStateException.class, () -> CheckpointCopy.read(FEES, "west", record, never));
    try (var a = FEES.reopen(0, disk, TILL)) {
      assertEquals(7, a.readLocal());
    }
    try (var a = Paxos.majority("full", 1).create(0, Journal.memory(), SUM)) {
      assertThrows(IllegalStateException.class, () -> a.pinCheckpoint(1));
    }
  }

  @Test
  void replayOnlyTheVotesAboveTheCut(@TempDir Path home) throws IOException {
    var disk = Journal.directory(home);
    var head = home.resolve("current");
    try (var a = FEES.create(0, disk, TILL)) {
      assertEquals(0, a.saveCheckpoint());
      a.prepare();
      a.submit(7L);
      var ticket = a.beginReadBarrier().startedRead().orElseThrow();
      assertTrue(a.readThrough(ticket).isPresent());
      assertEquals(2, a.saveCheckpoint());
      assertTrue(a.readThrough(ticket).isEmpty());
      var saved = Files.readAllBytes(head);
      assertEquals(2, a.saveCheckpoint());
      assertArrayEquals(saved, Files.readAllBytes(head));
      assertEquals(3, a.submit(3L).submittedSlot());
    }

    try (var back = FEES.reopen(0, disk, TILL)) {
      assertEquals(7L, back.readLocal());
      assertEquals(2, back.status().cut());
      assertEquals(2, back.status().delivered());
      assertEquals(List.of(new Step.Applied<>(3, 3L, 10L)), back.prepare().applied());
      assertEquals(10L, back.readLocal());
      assertEquals(4, back.beginReadBarrier().startedRead().orElseThrow().slot());
    }
  }

  @Test
  void aRestartedFollowerCanAskForTheTillAndThenTheSuffix() throws IOException {
    var fees = Paxos.majority("fees", 3).withCheckpoints("sum/1");
    try (var desks = new Simulation<>(fees, 42, TILL)) {
      desks.prepare(0);
      desks.drain();
      desks.submit(0, 7L);
      desks.drain();
      var read = desks.beginReadBarrier(0);
      desks.drain();
      assertEquals(2, desks.saveCheckpoint(0));
      desks.submit(0, 3L);
      desks.drain();
      assertEquals(10L, desks.readLocal(2));

      desks.crash(2);
      desks.restart(2);
      assertEquals(0L, desks.readLocal(2));
      long promise = desks.status(2).promised();
      desks.catchUp(2, 0);
      assertTrue(desks.deliverNext()); // C asks for slot one.
      assertTrue(desks.deliverNext()); // A offers its checkpoint.
      assertTrue(desks.deliverNext()); // C asks for the first page.
      desks.dropNext();
      assertEquals(0, desks.status(2).cut());

      desks.retry(2);
      desks.drain();
      assertEquals(7L, desks.readLocal(2));
      assertTrue(desks.applied(2).isEmpty());
      assertTrue(desks.readThrough(2, read).isEmpty());
      var follower = desks.status(2);
      assertEquals(Status.Phase.FOLLOWER, follower.phase());
      assertEquals(0, follower.ballot());
      assertEquals(promise, follower.promised());
      assertEquals(2, follower.delivered());
      assertEquals(2, follower.cut());
      assertEquals(Long.BYTES, follower.checkpointBytes());
      assertEquals(65538, follower.lastOpen());
      assertTrue(follower.issued().isEmpty());
      assertTrue(follower.headroom().isEmpty());

      desks.catchUp(2, 0);
      desks.duplicateNext();
      desks.drain();
      assertEquals(List.of(new Step.Applied<>(3, 3L, 10L)), desks.applied(2));
      assertEquals(10L, desks.readLocal(2));
      assertEquals(4, desks.submit(0, 1L));
    }
  }

  @Test
  void rejectTheWrongFormatBeforeRunningTheMachine() throws IOException {
    var disk = Journal.memory();
    var full = Paxos.majority("fees", 1);
    for (var name : List.of(" ", "羽".repeat(86))) {
      assertThrows(
          IllegalArgumentException.class, () -> new Paxos("fees", 1, 1, 1, Optional.of(name)));
    }
    assertThrows(IllegalArgumentException.class, () -> FEES.create(0, disk, SUM));
    var changed = SUM.snapshotsWith("sum/2", Codec.int64());
    assertThrows(IllegalArgumentException.class, () -> FEES.create(0, disk, changed));
    assertTrue(disk.load().isEmpty());

    try (var a = FEES.create(0, disk, TILL)) {
      a.prepare();
      a.submit(7L);
      a.saveCheckpoint();
    }
    assertThrows(IllegalStateException.class, () -> full.reopen(0, disk, TILL));
    var other = full.withCheckpoints("sum/2");
    // Check the codec against the group before opening. A matching codec
    // still needs the disk's original group and format on reopen.
    assertThrows(IllegalArgumentException.class, () -> FEES.reopen(0, disk, changed));
    assertThrows(IllegalStateException.class, () -> other.reopen(0, disk, changed));
    try (var a = full.create(0, Journal.memory(), TILL)) {
      assertThrows(IllegalStateException.class, a::saveCheckpoint);
    }
  }

  @Test
  void failedDecodingReleasesTheStore() throws IOException {
    var disk = Journal.memory();
    try (var a = FEES.create(0, disk, TILL)) {
      a.prepare();
      a.submit(7L);
      a.saveCheckpoint();
    }

    var broken =
        SUM.snapshotsWith(
            "sum/1",
            Codec.of(
                Codec.int64()::encode,
                bytes -> {
                  throw new IllegalArgumentException("Cannot restore the till");
                }));
    assertThrows(IllegalArgumentException.class, () -> FEES.reopen(0, disk, broken));
    try (var a = FEES.reopen(0, disk, TILL)) {
      assertEquals(7L, a.readLocal());
    }
  }

  @Test
  void aLargeStateLeavesTheOldVotesInPlace() throws IOException {
    var disk = Journal.memory();
    var large =
        SUM.snapshotsWith(
            "sum/1", Codec.of(state -> new byte[Paxos.MAX_STATE_BYTES + 1], Codec.int64()::decode));
    try (var a = FEES.create(0, disk, large)) {
      a.prepare();
      a.submit(7L);
      var before = disk.load().orElseThrow();
      assertThrows(IllegalArgumentException.class, a::saveCheckpoint);
      assertEquals(before, disk.load().orElseThrow());
      assertEquals(0, a.status().cut());
      assertEquals(2, a.submit(3L).submittedSlot());
    }
  }

  @Test
  void aFailedSaveCanLeaveEitherGeneration() throws IOException {
    for (boolean published : List.of(false, true)) {
      var disk = Journal.memory();
      var failing =
          new Journal.Storage() {
            private boolean unplug;

            @Override
            public Optional<Journal.Contents> load() throws IOException {
              return disk.load();
            }

            @Override
            public void save(Journal.Cursor next, byte[] data) throws IOException {
              if (!unplug || published) {
                disk.save(next, data);
              }
              if (unplug) {
                throw new IOException("Power cut");
              }
            }
          };

      try (var a = FEES.create(0, failing, TILL)) {
        a.prepare();
        a.submit(7L);
        failing.unplug = true;
        assertThrows(IOException.class, a::saveCheckpoint);
        assertThrows(StoppedException.class, a::readLocal);
      }

      try (var back = FEES.reopen(0, disk, TILL)) {
        assertEquals(published ? 1 : 0, back.status().cut());
        assertEquals(published ? 0 : 1, back.prepare().applied().size());
        assertEquals(7L, back.readLocal());
      }
    }
  }
}
