package org.quorumkit.paxos;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.file.Path;
import java.util.Optional;
import org.jspecify.annotations.NullMarked;

/// B wrote a promise and a vote. How much of the log survived the crash? Start at the published
/// base and replay the segment through the last complete batch. Keep one journal per voter. Never
/// roll it back or start a second copy of the voter.
@NullMarked
public sealed interface Journal permits Journal.Storage, DirectoryJournal {
  /// Give a new voter an empty private directory. Keep the directory across restarts. C++ and Java
  /// take the same writer lock until the replica closes. Use a local filesystem with `flock`,
  /// atomic rename and durable file and directory sync.
  ///
  /// @param path existing directory for this voter
  /// @return a journal the replica opens on its own thread
  static Journal directory(Path path) {
    return new DirectoryJournal(path);
  }

  /// Keep the same journal across simulated crashes. Process exit loses all the votes.
  ///
  /// @return a fresh simulated disk for one voter
  static Storage memory() {
    return new MemoryJournal();
  }

  /// The first publication is `(1, 1, 0)`. Each later save advances the sequence once. Treat both
  /// sequence numbers as unsigned 64-bit values.
  ///
  /// @param base sequence that started this segment
  /// @param sequence last complete save
  /// @param bytes published length of the segment
  record Cursor(long base, long sequence, int bytes) {
    /// {@return true when this save replaces the base and starts an empty segment}
    public boolean startsBase() {
      return bytes == 0;
    }
  }

  /// One publication. Keep the underlying bytes stable until the replica finishes opening.
  ///
  /// @param cursor position to resume from
  /// @param base full voter record at the start of the segment
  /// @param segment all published batches since the base, in order
  record Contents(Cursor cursor, ByteBuffer base, ByteBuffer segment) {
    /// Take a read-only view of the remaining bytes in each buffer.
    ///
    /// @param cursor last publication
    /// @param base voter record
    /// @param segment published batches
    public Contents(Cursor cursor, ByteBuffer base, ByteBuffer segment) {
      this.cursor = cursor;
      this.base = base.slice().asReadOnlyBuffer();
      this.segment = segment.slice().asReadOnlyBuffer();
    }

    /// {@return a fresh read-only view of the voter record}
    @Override
    public ByteBuffer base() {
      return base.asReadOnlyBuffer();
    }

    /// {@return a fresh read-only view of the published batches}
    @Override
    public ByteBuffer segment() {
      return segment.asReadOnlyBuffer();
    }
  }

  /// Implement this for a custom journal. Exclude other writers from the first load through close.
  /// The replica calls both methods on its own thread. Never call back into the replica.
  non-sealed interface Storage extends Journal {
    /// Read the base and exactly the segment bytes named by the last publication.
    ///
    /// @return the latest publication, empty only for a new voter
    /// @throws IOException on missing or damaged records or an I/O failure
    Optional<Contents> load() throws IOException;

    /// Publish a new base when [Cursor#startsBase] is true. Otherwise append the batch at the
    /// previous cursor's byte count. Sync the data before publishing the new cursor. Wait for both
    /// to survive a crash before returning. An error stops the replica. The write may have
    /// succeeded.
    ///
    /// @param next position after this save
    /// @param data one complete base or batch, owned by the store
    /// @throws IOException if publication fails or its outcome is unknown
    void save(Cursor next, byte[] data) throws IOException;
  }
}
