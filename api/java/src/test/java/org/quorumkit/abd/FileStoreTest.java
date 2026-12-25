package org.quorumkit.abd;

import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;
import org.quorumkit.machine.Codec;

@NullMarked
class FileStoreTest {
  private static final Abd SIGN = Abd.singleWriter("sign", 1, 0);

  @Test
  void theHostOwnsTheLockUntilItClosesTheStore(@TempDir Path directory) throws IOException {
    try (var store = new FileStore(directory)) {
      try (var peer = SIGN.create(0, store, "Moon", Codec.utf8())) {
        assertThrows(IllegalStateException.class, store::close);
        assertEquals(1, peer.beginWrite("Steve").written().orElseThrow().tag().counter());
      }

      assertThrows(IOException.class, () -> new FileStore(directory.resolve(".")));
      var first = store.load().orElseThrow();
      assertThrows(IOException.class, () -> store.save(first));
      assertArrayEquals(first.bytes(), store.load().orElseThrow().bytes());
    }

    try (var disk = new FileStore(directory);
        var peer = SIGN.reopen(0, disk, "Moon", Codec.utf8())) {
      assertEquals("Steve", peer.beginRead().read().orElseThrow().value());
      var receipt = peer.beginWrite("Shirley").written().orElseThrow();
      assertEquals(new Request(0, 3), receipt.request());
      assertEquals(new Tag(2, 0), receipt.tag());
    }
  }

  @Test
  void aPartialFileNeverStartsAnEmptyRegister(@TempDir Path directory) throws IOException {
    var file = directory.resolve("image");
    try (var store = new FileStore(directory)) {
      assertTrue(store.load().isEmpty());
      assertThrows(IllegalStateException.class, () -> SIGN.reopen(0, store, "Moon", Codec.utf8()));
      try (var peer = SIGN.create(0, store, "Moon", Codec.utf8())) {
        peer.beginWrite("Steve");
      }

      var damaged = Files.readAllBytes(file);
      damaged[Long.BYTES - 1] = 1;
      Files.write(file, damaged);
      assertThrows(IllegalStateException.class, () -> SIGN.reopen(0, store, "Moon", Codec.utf8()));

      Files.write(file, new byte[4]);
      assertThrows(IOException.class, () -> SIGN.create(0, store, "Moon", Codec.utf8()));
      assertEquals(4, Files.size(file));
      Files.write(file, new byte[200000]);
      assertThrows(IOException.class, store::load);
    }
  }
}
