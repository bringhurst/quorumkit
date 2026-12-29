package org.quorumkit.history;

import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertInstanceOf;
import static org.junit.jupiter.api.Assertions.assertThrows;

import java.util.List;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;

@NullMarked
final class LogReadingTest {
  @Test
  void theShorterListCanAgree() {
    var x = new byte[] {'x'};
    var north = new LogReading(7, 10, List.of(x, new byte[] {'y'}));
    var south = new LogReading(7, 20, List.of(x));
    assertEquals(new LogReading.Agreement(1), north.checkAgainst(south));

    var suffix = new LogReading(7, 20, List.of(new byte[] {'z'}), 1, List.of());
    assertEquals(new LogReading.MissingPrefix(20, 1), north.checkAgainst(suffix));
    assertEquals(new LogReading.MissingPrefix(20, 1), suffix.checkAgainst(north));

    var restored = new LogReading(7, 20, List.of(new byte[] {'z'}), 1, List.of(x));
    var conflict = assertInstanceOf(LogReading.Conflict.class, north.checkAgainst(restored));
    assertEquals(1, conflict.offset());
    assertEquals(10, conflict.left().reader());
    assertEquals(20, conflict.right().reader());
    assertArrayEquals(new byte[] {'y'}, conflict.left().bytes());
    assertArrayEquals(new byte[] {'z'}, conflict.right().bytes());
  }

  @Test
  void theCallerCanReuseBothBuffers() {
    var bytes = new byte[] {0, -1};
    var north = new LogReading(-1L, 10, List.of(new byte[0], bytes));
    bytes[1] = 1;
    var south = new LogReading(-1L, 20, List.of(new byte[0], bytes));

    var conflict = assertInstanceOf(LogReading.Conflict.class, north.checkAgainst(south));
    assertEquals(1, conflict.offset());
    var copy = conflict.left().bytes();
    copy[1] = 2;
    assertArrayEquals(new byte[] {0, -1}, conflict.left().bytes());
    assertArrayEquals(bytes, conflict.right().bytes());
  }

  @Test
  void theLogAndBaseUseAll64Bits() {
    var north = new LogReading(7, 10, List.of());
    var compacted = new LogReading(7, -1L, List.of(), -1L, List.of());
    assertEquals(new LogReading.MissingPrefix(-1L, -1L), north.checkAgainst(compacted));

    var other = new LogReading(Long.MIN_VALUE + 7, 20, List.of());
    assertThrows(IllegalArgumentException.class, () -> north.checkAgainst(other));
  }
}
