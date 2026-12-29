package org.quorumkit.abd;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.io.IOException;
import java.util.List;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.quorumkit.machine.Codec;

@NullMarked
class SimulationTest {
  private static final Abd SIGN = Abd.singleWriter("sign", 3, 0);

  @Test
  void theSecondReaderFindsTheFirstReadersCopy() throws IOException {
    for (long seed : List.of(1L, 2L, 7L, 21L, 42L, 100L, 1729L, 65537L)) {
      assertEquals(interrupt(seed), interrupt(seed));
    }
  }

  private static List<String> interrupt(long seed) throws IOException {
    try (var sign = new Simulation<>(SIGN, seed, "Gale", Codec.utf8())) {
      var attempt = sign.beginWrite(0, "Steve");
      sign.duplicateNext();
      sign.dropNext();
      sign.crash(0);
      sign.isolate(0);
      sign.drain();
      assertTrue(sign.receipt(attempt).isEmpty());
      assertEquals("Gale", sign.read(2));
      sign.drain();

      sign.restart(0);
      sign.healNetwork();
      sign.isolate(2);
      assertEquals("Steve", sign.read(1));
      sign.drain();
      assertEquals(new Tag(0, 0), sign.status(2).local());

      sign.crash(0);
      sign.healNetwork();
      assertEquals("Steve", sign.read(2));
      assertTrue(sign.receipt(attempt).isEmpty());
      assertTrue(sign.trace().stream().noneMatch(event -> event.contains("Steve")));
      return sign.trace();
    }
  }

  @Test
  void theNextCallerCannotStealAPendingRequest() throws IOException {
    try (var sign = SIGN.simulate("Gale", Codec.utf8())) {
      sign.isolate(0);
      var request = assertThrows(PendingException.class, () -> sign.write(0, "Steve")).request();
      assertThrows(IllegalStateException.class, () -> sign.write(0, "Shirley"));
      assertEquals(request, sign.status(0).pending().orElseThrow());
      assertTrue(sign.receipt(request).isEmpty());

      sign.healNetwork();
      sign.retry(0);
      sign.drain();
      var receipt = sign.receipt(request).orElseThrow();
      assertEquals(new Tag(1, 0), receipt.tag());
      assertEquals(receipt.tag(), sign.readWithTag(2).tag());
    }
  }

  @Test
  void inFlightRepliesCannotFinishAnotherRead() throws IOException {
    try (var sign = SIGN.simulate("Gale", Codec.utf8())) {
      var old = sign.beginRead(1);
      assertTrue(sign.deliverNext());
      sign.crash(1);
      sign.restart(1);

      var current = sign.beginRead(1);
      assertEquals(old.sequence() + 1, current.sequence());
      sign.drain();
      assertEquals("Gale", sign.answer(current).orElseThrow().value());
      assertTrue(sign.answer(old).isEmpty());
    }
  }

  @Test
  void aReadAfterBothReceiptsFindsTheGreaterTag() throws IOException {
    var group = Abd.multiWriter("race", 3);
    for (int seed = 0; seed < 128; seed++) {
      try (var sign = new Simulation<>(group, seed, "Gale", Codec.utf8())) {
        var alice = sign.beginWrite(0, "Steve");
        var bob = sign.beginWrite(1, "Shirley");
        sign.duplicateNext();
        sign.drain();

        var first = sign.receipt(alice).orElseThrow().tag();
        var second = sign.receipt(bob).orElseThrow().tag();
        assertEquals(0, first.writer());
        assertEquals(1, second.writer());
        var reading = sign.readWithTag(2);
        assertEquals(first.compareTo(second) > 0 ? "Steve" : "Shirley", reading.value());
        assertEquals(first.compareTo(second) > 0 ? first : second, reading.tag());

        sign.crash(0);
        sign.crash(1);
        sign.restart(1);
        sign.restart(0);
        var next = sign.write(0, "");
        assertTrue(next.tag().counter() > reading.tag().counter());
        assertEquals("", sign.read(1));
      }
    }
  }

  @Test
  void everyPeerCanWrite() throws IOException {
    for (int size : List.of(1, 2, 3, 64)) {
      var group = Abd.multiWriter("windows-" + size, size);
      try (var sign = group.simulate(0L, Codec.int64())) {
        assertEquals(new Tag(1, size - 1), sign.write(size - 1, 7L).tag());
        assertEquals(new Tag(2, 0), sign.write(0, 8L).tag());
        assertEquals(8L, sign.read(size - 1));
      }
    }
  }

  @Test
  void directCallsWorkWithOnePeerAndWithTheLastPeerAsWriter() throws IOException {
    for (int size : List.of(1, 2, 3, 4, 5, 64)) {
      var group = Abd.singleWriter("doors-" + size, size, size - 1);
      try (var sign = group.simulate(0L, Codec.int64())) {
        var receipt = sign.write(size - 1, 7L);
        var read = sign.readWithTag(0);
        assertEquals(7L, read.value());
        assertEquals(new Tag(1, size - 1), read.tag());
        assertEquals(receipt.tag(), read.tag());
      }
    }
  }
}
