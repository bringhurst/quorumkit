package org.quorumkit.abd;

import static java.nio.charset.StandardCharsets.UTF_8;
import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.io.IOException;
import java.nio.file.Files;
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

  @Test
  void carryTwoWritersAndTheirLatePacketsAcrossRestarts(@TempDir Path directory) throws Exception {
    var first = Files.createDirectory(directory.resolve("first"));
    var second = Files.createDirectory(directory.resolve("second"));
    var group = Abd.multiWriter("doors", 2);

    try (var firstDisk = new FileStore(first);
        var secondDisk = new FileStore(second);
        var a = group.create(0, firstDisk, MOON, BYTES);
        var b = group.create(1, secondDisk, MOON, BYTES)) {
      // Both reports see Moon. Each writer gets counter one.
      var askA = a.beginWrite(new byte[0]);
      var askB = b.beginWrite("星".getBytes(UTF_8));
      var reportA = a.receive(1, packet(askB));
      var reportB = b.receive(0, packet(askA));
      var copyA = a.receive(1, packet(reportB));
      var copyB = b.receive(0, packet(reportA));
      assertEquals(new Tag(1, 0), a.status().local());
      assertEquals(new Tag(1, 1), b.status().local());

      var ack = a.receive(1, packet(copyB));
      assertEquals(new Tag(1, 1), b.receive(0, packet(ack)).written().orElseThrow().tag());
      Files.write(directory.resolve("late-ack"), packet(b.receive(0, packet(copyA))));
    }

    exchange(directory, "writers");

    try (var firstDisk = new FileStore(first);
        var secondDisk = new FileStore(second);
        var a = group.reopen(0, firstDisk, MOON, BYTES);
        var b = group.reopen(1, secondDisk, MOON, BYTES)) {
      assertEquals(new Tag(2, 0), a.status().local());
      assertEquals(new Tag(3, 1), b.status().local());
      var late = a.receive(1, Files.readAllBytes(directory.resolve("late-copy")));
      assertEquals(new Tag(3, 1), a.status().local());

      var read = a.beginRead();
      var report = b.receive(0, packet(read));
      var copy = a.receive(1, packet(report));
      var ack = b.receive(0, packet(copy));
      var answer = a.receive(1, packet(ack)).read().orElseThrow();
      assertEquals(new Request(0, 3), answer.request());
      assertArrayEquals(new byte[] {0, -1}, answer.value());

      var query = b.beginWrite(new byte[0]);
      var reply = a.receive(1, packet(query));
      var next = b.receive(0, packet(reply));
      assertTrue(b.receive(0, packet(late)).written().isEmpty());
      var saved = a.receive(1, packet(next));
      var receipt = b.receive(0, packet(saved)).written().orElseThrow();
      assertEquals(new Request(1, 3), receipt.request());
      assertEquals(new Tag(4, 1), receipt.tag());
    }
  }

  private static byte[] packet(Step<byte[]> step) {
    assertEquals(1, step.outgoing().size());
    return step.outgoing().getFirst().bytes();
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
