package org.quorumkit.paxos;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import java.util.Optional;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.paxos.Journal.Contents;
import org.quorumkit.paxos.Journal.Cursor;

@NullMarked
class JournalPublicationTest {
  private static final Paxos GROUP = Paxos.majority("file", 1);
  private static final StateMachine<String, String, String> NAMES =
      StateMachine.returningNewState("Gale", Codec.utf8(), (before, name) -> name)
          .snapshotsWith("till/1", Codec.utf8());

  private static final class Notebook implements Journal.Storage {
    private final Journal.Storage disk = Journal.memory();
    private final List<Integer> writes = new ArrayList<>();
    private long interrupt;
    private boolean after;

    @Override
    public Optional<Contents> load() throws IOException {
      return disk.load();
    }

    @Override
    public void save(Cursor next, byte[] data) throws IOException {
      writes.add(data.length);
      if (next.sequence() != interrupt || after) {
        disk.save(next, data);
      }

      if (next.sequence() == interrupt) {
        throw new IOException("Power cut");
      }
    }
  }

  // A restart with one old command spends two saves in prepare(). Interrupt either save. No
  // application call may escape. The next ballot must cover every promise that reached disk.
  @Test
  void losePowerDuringTakeover() throws IOException {
    for (long failAt : List.of(4L, 5L)) {
      for (boolean after : List.of(false, true)) {
        var book = new Notebook();
        try (var peer = GROUP.create(0, book, NAMES)) {
          peer.prepare();
          peer.submit("Steve");
        }

        var applied = new ArrayList<String>();
        var till =
            StateMachine.returningNewState(
                "Gale",
                Codec.utf8(),
                (before, name) -> {
                  applied.add(name);
                  return name;
                });
        book.interrupt = failAt;
        book.after = after;

        try (var peer = GROUP.reopen(0, book, till)) {
          assertThrows(IOException.class, peer::prepare);
          assertThrows(StoppedException.class, peer::readLocal);
          assertTrue(applied.isEmpty());
        }

        long sequence = after ? failAt : failAt - 1;
        assertEquals(sequence, book.load().orElseThrow().cursor().sequence());
        assertEquals(failAt, book.writes.size());
        assertEquals(99, book.writes.get(3));
        if (failAt == 5) {
          assertEquals(117, book.writes.get(4));
        }

        try (var back = GROUP.reopen(0, book.disk, till)) {
          assertEquals(sequence >= 4 ? 2 : 1, back.status().promised());
          back.prepare();
          assertEquals(List.of("Steve"), applied);
        }
      }
    }
  }

  @Test
  void onlyTheNewBatchesCrossTheBridge() throws IOException {
    var named = new VotingSets("file", 1, List.of(1L), List.of(1L));
    for (PaxosGroup policy : List.of(GROUP, named)) {
      var group = policy.withCheckpoints("till/1");
      int header = policy instanceof VotingSets ? 116 : 105;
      for (int size : List.of(0, Paxos.MAX_STATE_BYTES)) {
        var book = new Notebook();
        var till =
            NAMES.snapshotsWith("till/1", Codec.of(name -> new byte[size], bytes -> "Alice"));
        try (var peer = group.create(0, book, till)) {
          peer.prepare();
          peer.submit("Alice");
          peer.saveCheckpoint();
          book.writes.clear();

          peer.prepare();
          for (int i = 0; i < 8; i++) {
            peer.submit("x".repeat(64));
          }
          peer.beginReadBarrier();
          peer.prepare();
        }

        var expected = new ArrayList<Integer>();
        expected.add(header);
        for (int i = 0; i < 8; i++) {
          expected.add(header + 77);
        }
        expected.add(header + 17);
        expected.add(header);
        expected.add(header + 8 * 77 + 17);
        assertEquals(expected, book.writes);
      }
    }
  }

  @Test
  void bothOwnersPublishTheSameBytes(@TempDir Path home) throws IOException {
    var group = GROUP.withCheckpoints("till/1");
    var book = Journal.memory();
    for (var disk : List.of(book, Journal.directory(home))) {
      try (var peer = group.create(0, disk, NAMES)) {
        peer.prepare();
        peer.submit("Alice");
        peer.saveCheckpoint();
        peer.submit("羽\0");
        peer.beginReadBarrier();
      }

      try (var peer = group.reopen(0, disk, NAMES)) {
        assertEquals("Alice", peer.readLocal());
        assertEquals(1, peer.prepare().applied().size());
        assertEquals("羽\0", peer.readLocal());
      }
    }

    var saved = book.load().orElseThrow();
    assertEquals(new Cursor(4, 8, saved.segment().remaining()), saved.cursor());
    assertEquals(saved.base(), ByteBuffer.wrap(Files.readAllBytes(home.resolve("base.1"))));
    assertEquals(saved.segment(), ByteBuffer.wrap(Files.readAllBytes(home.resolve("segment.1"))));
  }
}
