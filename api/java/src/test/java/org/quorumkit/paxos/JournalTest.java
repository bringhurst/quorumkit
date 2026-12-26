package org.quorumkit.paxos;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ReadOnlyBufferException;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.quorumkit.paxos.Journal.Cursor;

@NullMarked
class JournalTest {
  @Test
  void aReaderCanFinishThePreviousSegmentAfterRotation() throws IOException {
    var journal = Journal.memory();
    assertTrue(journal.load().isEmpty());

    var base = new byte[] {1};
    journal.save(new Cursor(1, 1, 0), base);
    base[0] = 0;
    var promise = new byte[] {2, 3};
    journal.save(new Cursor(1, 2, 2), promise);
    promise[0] = 0;
    var first = journal.load().orElseThrow();

    journal.save(new Cursor(1, 3, 3), new byte[] {4});
    var last = journal.load().orElseThrow();
    journal.save(new Cursor(4, 4, 0), new byte[] {5});
    var next = journal.load().orElseThrow();

    assertEquals(1, first.base().get());
    assertEquals(1, first.base().get());
    assertThrows(ReadOnlyBufferException.class, () -> first.base().put((byte) 0));
    assertEquals(ByteBuffer.wrap(new byte[] {2, 3}), first.segment());
    assertEquals(ByteBuffer.wrap(new byte[] {2, 3, 4}), last.segment());
    assertEquals(5, next.base().get());
    assertEquals(0, next.segment().remaining());
  }

  @Test
  void aGapOrASecondCopyCannotMoveTheCursor() throws IOException {
    var journal = Journal.memory();
    var base = new Cursor(1, 1, 0);
    var data = new byte[] {1};
    assertThrows(IllegalArgumentException.class, () -> journal.save(new Cursor(1, 1, 1), data));
    journal.save(base, data);

    assertThrows(IllegalArgumentException.class, () -> journal.save(base, data));
    assertThrows(IllegalArgumentException.class, () -> journal.save(new Cursor(1, 3, 1), data));
    assertThrows(IllegalArgumentException.class, () -> journal.save(new Cursor(1, 2, 0), data));
    assertThrows(IllegalArgumentException.class, () -> journal.save(new Cursor(1, 2, 2), data));
    assertThrows(IllegalArgumentException.class, () -> journal.save(new Cursor(2, 2, 1), data));
    assertEquals(base, journal.load().orElseThrow().cursor());
  }
}
