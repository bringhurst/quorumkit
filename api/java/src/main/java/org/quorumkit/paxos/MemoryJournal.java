package org.quorumkit.paxos;

import java.io.ByteArrayOutputStream;
import java.nio.ByteBuffer;
import java.util.Optional;
import org.jspecify.annotations.NullMarked;

/// Keep the base intact across a run of votes. Copy the published segment once on restart.
@NullMarked
final class MemoryJournal implements Journal.Storage {
  private Optional<Cursor> current = Optional.empty();
  private ByteBuffer base = ByteBuffer.allocate(0);
  private ByteArrayOutputStream segment = new ByteArrayOutputStream();

  @Override
  public Optional<Contents> load() {
    return current.map(
        cursor -> new Contents(cursor, base, ByteBuffer.wrap(segment.toByteArray())));
  }

  @Override
  public void save(Cursor next, byte[] data) {
    if (data.length == 0 || next.base() == 0 || next.sequence() == 0) {
      throw new IllegalArgumentException("Missing Paxos journal data or sequence");
    }

    long previous = current.map(Cursor::sequence).orElse(0L);
    if (next.sequence() != previous + 1) {
      throw new IllegalArgumentException("Gap in Paxos journal");
    }

    var published = Optional.of(next);
    if (next.startsBase()) {
      if (next.base() != next.sequence()) {
        throw new IllegalArgumentException("Wrong Paxos base sequence");
      }

      var replacement = ByteBuffer.wrap(data.clone());
      segment = new ByteArrayOutputStream();
      base = replacement;
    } else {
      if (current.isEmpty()
          || current.orElseThrow().base() != next.base()
          || next.bytes() != (long) segment.size() + data.length) {
        throw new IllegalArgumentException("Wrong Paxos batch position");
      }

      segment.writeBytes(data);
    }

    current = published;
  }
}
