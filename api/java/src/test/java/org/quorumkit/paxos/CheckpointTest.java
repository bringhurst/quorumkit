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
  private static final Paxos SHOP = Paxos.majority("club", 1).withCheckpoints("sum/1");
  private static final StateMachine<Long, Long, Long> SUM =
      StateMachine.returningNewState(0L, Codec.int64(), Long::sum);
  private static final StateMachine<Long, Long, Long> TILL = SUM.snapshotsWith(Codec.int64());

  @Test
  void replayOnlyTheVotesAboveTheCut(@TempDir Path home) throws IOException {
    var disk = Journal.directory(home);
    var head = home.resolve("current");
    try (var a = SHOP.create(0, disk, TILL)) {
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

    try (var back = SHOP.reopen(0, disk, TILL)) {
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
    var club = Paxos.majority("club", 3).withCheckpoints("sum/1");
    try (var shop = new Simulation<>(club, 42, TILL)) {
      shop.prepare(0);
      shop.drain();
      shop.submit(0, 7L);
      shop.drain();
      var read = shop.beginReadBarrier(0);
      shop.drain();
      assertEquals(2, shop.saveCheckpoint(0));
      shop.submit(0, 3L);
      shop.drain();
      assertEquals(10L, shop.readLocal(2));

      shop.crash(2);
      shop.restart(2);
      assertEquals(0L, shop.readLocal(2));
      long promise = shop.status(2).promised();
      shop.catchUp(2, 0);
      assertTrue(shop.deliverNext()); // C asks for slot one.
      assertTrue(shop.deliverNext()); // A offers its checkpoint.
      assertTrue(shop.deliverNext()); // C asks for the first page.
      shop.dropNext();
      assertEquals(0, shop.status(2).cut());

      shop.retry(2);
      shop.drain();
      assertEquals(7L, shop.readLocal(2));
      assertTrue(shop.applied(2).isEmpty());
      assertTrue(shop.readThrough(2, read).isEmpty());
      assertEquals(new Status(Status.Phase.FOLLOWER, 0, promise, 2, 2), shop.status(2));

      shop.catchUp(2, 0);
      shop.duplicateNext();
      shop.drain();
      assertEquals(List.of(new Step.Applied<>(3, 3L, 10L)), shop.applied(2));
      assertEquals(10L, shop.readLocal(2));
      assertEquals(4, shop.submit(0, 1L));
    }
  }

  @Test
  void rejectTheWrongFormatBeforeRunningTheMachine() throws IOException {
    var disk = Journal.memory();
    var full = Paxos.majority("club", 1);
    for (var name : List.of(" ", "星".repeat(86))) {
      assertThrows(
          IllegalArgumentException.class, () -> new Paxos("club", 1, 1, 1, Optional.of(name)));
    }
    assertThrows(IllegalArgumentException.class, () -> SHOP.create(0, disk, SUM));
    assertTrue(disk.load().isEmpty());

    try (var a = SHOP.create(0, disk, TILL)) {
      a.prepare();
      a.submit(7L);
      a.saveCheckpoint();
    }
    assertThrows(IllegalStateException.class, () -> full.reopen(0, disk, TILL));
    var other = full.withCheckpoints("sum/2");
    assertThrows(IllegalStateException.class, () -> other.reopen(0, disk, TILL));
    try (var a = full.create(0, Journal.memory(), TILL)) {
      assertThrows(IllegalStateException.class, a::saveCheckpoint);
    }
  }

  @Test
  void failedDecodingReleasesTheStore() throws IOException {
    var disk = Journal.memory();
    try (var a = SHOP.create(0, disk, TILL)) {
      a.prepare();
      a.submit(7L);
      a.saveCheckpoint();
    }

    var broken =
        SUM.snapshotsWith(
            Codec.of(
                Codec.int64()::encode,
                bytes -> {
                  throw new IllegalArgumentException("Cannot restore the till");
                }));
    assertThrows(IllegalArgumentException.class, () -> SHOP.reopen(0, disk, broken));
    try (var a = SHOP.reopen(0, disk, TILL)) {
      assertEquals(7L, a.readLocal());
    }
  }

  @Test
  void aLargeStateLeavesTheOldVotesInPlace() throws IOException {
    var disk = Journal.memory();
    var large =
        SUM.snapshotsWith(
            Codec.of(state -> new byte[Paxos.MAX_STATE_BYTES + 1], Codec.int64()::decode));
    try (var a = SHOP.create(0, disk, large)) {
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

      try (var a = SHOP.create(0, failing, TILL)) {
        a.prepare();
        a.submit(7L);
        failing.unplug = true;
        assertThrows(IOException.class, a::saveCheckpoint);
        assertThrows(StoppedException.class, a::readLocal);
      }

      try (var back = SHOP.reopen(0, disk, TILL)) {
        assertEquals(published ? 1 : 0, back.status().cut());
        assertEquals(published ? 0 : 1, back.prepare().applied().size());
        assertEquals(7L, back.readLocal());
      }
    }
  }
}
