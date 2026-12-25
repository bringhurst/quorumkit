package org.quorumkit.abd;

import static java.nio.charset.StandardCharsets.UTF_8;
import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;

import java.io.IOException;
import java.nio.file.Path;
import java.util.List;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;
import org.quorumkit.machine.Codec;

@NullMarked
class ExchangeTest {
  private static final Abd SIGN = Abd.singleWriter("sign", 1, 0);
  private static final byte[] MOON = "Moon".getBytes(UTF_8);
  private static final Codec<byte[]> BYTES = Codec.of(byte[]::clone, byte[]::clone);

  @Test
  void reopenOneDiskInTwoLanguages(@TempDir Path directory) throws Exception {
    var fromJava = List.of(new byte[0], "星".getBytes(UTF_8), new byte[] {0, -1});
    var fromCpp = List.of(new byte[] {-1, 0, 'A'}, new byte[0], "月".getBytes(UTF_8));

    try (var disk = new FileStore(directory);
        var door = SIGN.create(0, disk, MOON, BYTES)) {
      assertEquals(new Tag(0, 0), door.status().local());
      assertThrows(IOException.class, () -> new FileStore(directory));
      exchange(directory, "locked");
    }

    for (int turn = 0; turn < fromJava.size(); turn++) {
      try (var disk = new FileStore(directory);
          var door = SIGN.reopen(0, disk, MOON, BYTES)) {
        var receipt = door.beginWrite(fromJava.get(turn)).written().orElseThrow();
        assertEquals(new Tag(2L * turn + 1, 0), receipt.tag());
        assertEquals(new Request(0, 4L * turn + 1), receipt.request());
      }

      exchange(directory, Integer.toString(turn));

      try (var disk = new FileStore(directory);
          var door = SIGN.reopen(0, disk, MOON, BYTES)) {
        var answer = door.beginRead().read().orElseThrow();
        assertArrayEquals(fromCpp.get(turn), answer.value());
        assertEquals(new Tag(2L * turn + 2, 0), answer.tag());
        assertEquals(new Request(0, 4L * turn + 4), answer.request());
      }
    }
  }

  private static void exchange(Path directory, String turn)
      throws IOException, InterruptedException {
    var program = System.getProperty("quorumkit.exchange");
    if (program == null) {
      throw new IllegalStateException("No C++ register executable");
    }

    var process =
        new ProcessBuilder(program, turn).directory(directory.toFile()).inheritIO().start();
    assertEquals(0, process.waitFor());
  }
}
