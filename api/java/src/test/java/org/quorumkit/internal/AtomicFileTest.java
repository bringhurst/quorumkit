package org.quorumkit.internal;

import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;

import java.io.IOException;
import java.nio.channels.ClosedChannelException;
import java.nio.channels.FileChannel;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.List;
import java.util.Optional;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.paxos.StoppedException;
import org.quorumkit.paxos.Store;
import org.quorumkit.paxos.fast.FastPaxos;

@NullMarked
class AtomicFileTest {
  // Fail one sync. File data must precede the rename. A directory sync follows it.
  @NullMarked
  private static final class Cut implements AtomicFile.Sync {
    private final int failAt;
    private int calls;

    Cut(int failAt) {
      this.failAt = failAt;
    }

    @Override
    public void force(FileChannel channel) throws IOException {
      if (++calls == failAt) {
        channel.close();
      }
      channel.force(true);
    }
  }

  @Test
  void onlyTheDirectorySyncCanFailAfterPublication(@TempDir Path home) throws IOException {
    var path = home.resolve("image");
    var old = new byte[] {1, 2};
    var next = new byte[] {3, 4};

    for (int failAt : List.of(1, 2)) {
      new AtomicFile(path).replace(old);
      var file = new AtomicFile(path, new Cut(failAt));
      assertThrows(ClosedChannelException.class, () -> file.replace(next));
      assertArrayEquals(failAt == 1 ? old : next, Files.readAllBytes(path));

      try (var entries = Files.list(home)) {
        assertEquals(List.of(path), entries.toList());
      }
    }
  }

  @Test
  void aFailedRenameLeavesNoSibling(@TempDir Path home) throws IOException {
    var directory = Files.createDirectory(home.resolve("occupied"));
    var file = new AtomicFile(directory);
    assertThrows(IOException.class, () -> file.replace(new byte[] {1}));

    try (var entries = Files.list(home)) {
      assertEquals(List.of(directory), entries.toList());
    }
  }

  @Test
  void recoveryNeedsASyncEvenWhenTheFileIsMissing(@TempDir Path home) throws IOException {
    var file = new AtomicFile(home.resolve("image"), new Cut(1));
    assertThrows(ClosedChannelException.class, () -> file.recover(2));
    assertEquals(Optional.empty(), file.recover(2));

    file.replace(new byte[] {1, 2});
    assertThrows(IOException.class, () -> file.recover(1));
    assertArrayEquals(new byte[] {1, 2}, file.recover(2).orElseThrow());
  }

  @Test
  void retryTheDirectorySyncBeforeServingAVote(@TempDir Path home) throws IOException {
    var drawing = new FastPaxos("fees", 1, 1, 1, 1);
    var till = StateMachine.returningNewState(0L, Codec.int64(), Long::sum);

    // First sync the old directory entry. Spend the next two syncs on a new promise.
    // The vote then fails on the file (4) or directory (5).
    for (int failAt : List.of(4, 5)) {
      var path = home.resolve("votes" + failAt);
      try (var peer = drawing.create(0, Store.file(path), till)) {
        assertEquals(0, peer.status().promised());
      }

      var disk = new Disk(path, new Cut(failAt));
      try (var peer = drawing.reopen(0, disk, till)) {
        peer.openFast();
        assertThrows(ClosedChannelException.class, () -> peer.propose(1, 7L));
        assertThrows(StoppedException.class, peer::retry);
      }

      var recovery = new Disk(path, new Cut(1));
      assertThrows(ClosedChannelException.class, () -> drawing.reopen(0, recovery, till));
      try (var peer = drawing.reopen(0, recovery, till)) {
        peer.recover(0L);
        assertEquals(failAt == 4 ? 0L : 7L, peer.readLocal());
      }
    }
  }

  @NullMarked
  private static final class Disk implements Store {
    private final AtomicFile image;

    Disk(Path path, Cut cut) {
      image = new AtomicFile(path, cut);
    }

    @Override
    public Optional<byte[]> load() throws IOException {
      return image.recover(4096);
    }

    @Override
    public void save(byte[] bytes) throws IOException {
      image.replace(bytes);
    }
  }
}
