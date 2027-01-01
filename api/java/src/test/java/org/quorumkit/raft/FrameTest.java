package org.quorumkit.raft;

import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;

import java.nio.ByteBuffer;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;

/// How many bytes can the next field claim? Reject the count before allocating a Java array.
@NullMarked
class FrameTest {
  private static NativeDriver.Cursor field(int size) {
    return new NativeDriver.Cursor(
        ByteBuffer.allocate(7).putInt(size).put(new byte[] {7, 0, 2}).flip());
  }

  @Test
  void checkTheCountBeforeCopying() {
    assertArrayEquals(new byte[] {7, 0, 2}, field(3).bytes());
    assertThrows(IllegalStateException.class, () -> field(-1).bytes());
    assertThrows(IllegalStateException.class, () -> field(4).bytes());
    assertThrows(IllegalStateException.class, () -> field(Integer.MAX_VALUE).bytes());
    assertThrows(IllegalStateException.class, () -> field(3).bytes(2));

    var full = field(3);
    assertArrayEquals(new byte[] {7, 0, 2}, full.bytes(3));
    full.end();
    var extra = field(2);
    assertArrayEquals(new byte[] {7, 0}, extra.bytes());
    assertThrows(IllegalStateException.class, extra::end);
  }

  @Test
  void requireExactlyOneImageBeforeDecoding() {
    assertArrayEquals(new byte[] {7, 0, 2}, field(3).snapshot());
    assertThrows(IllegalStateException.class, () -> field(2).snapshot());
    assertThrows(IllegalStateException.class, () -> field(4).snapshot());
    for (int bytes = 0; bytes < Integer.BYTES; ++bytes) {
      var shortCount = new NativeDriver.Cursor(ByteBuffer.allocate(bytes));
      assertThrows(IllegalStateException.class, shortCount::snapshot);
    }
  }

  @Test
  void refuseAnUnknownUpdateOrShortBatch() {
    for (byte kind : new byte[] {-1, 3, 127}) {
      var row = new NativeDriver.Cursor(ByteBuffer.wrap(new byte[] {kind}));
      assertThrows(IllegalStateException.class, row::update);
    }
    var flag = new NativeDriver.Cursor(ByteBuffer.wrap(new byte[] {2}));
    assertThrows(IllegalStateException.class, flag::flag);
    assertThrows(IllegalStateException.class, () -> field(-1).requests());
    assertThrows(IllegalStateException.class, () -> field(Integer.MAX_VALUE).requests());
    assertThrows(IllegalStateException.class, () -> field(1).requests());
    var header = new NativeDriver.Cursor(ByteBuffer.allocate(21).putInt(0, 1));
    assertEquals(1, header.requests());
  }
}
