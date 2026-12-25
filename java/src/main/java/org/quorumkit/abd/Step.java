package org.quorumkit.abd;

import java.util.List;
import java.util.Optional;
import org.jspecify.annotations.NullMarked;

/// What happened during one event? A one-peer register can start and finish a call at once.
///
/// @param <T> type of the stored value
/// @param started request number assigned during this event, if any
/// @param outgoing packets to send under this peer's authenticated identity
/// @param read completed read, if any
/// @param written completed write, if any
@NullMarked
public record Step<T>(
    Optional<Request> started,
    List<Packet> outgoing,
    Optional<ReadResult<T>> read,
    Optional<WriteReceipt> written) {
  /// Take a snapshot of a single event.
  ///
  /// @param started newly reserved request
  /// @param outgoing packets ready to send
  /// @param read answer for a reader
  /// @param written receipt for a writer
  public Step(
      Optional<Request> started,
      List<Packet> outgoing,
      Optional<ReadResult<T>> read,
      Optional<WriteReceipt> written) {
    this.started = started;
    this.outgoing = List.copyOf(outgoing);
    this.read = read;
    this.written = written;

    if (read.isPresent() && written.isPresent()) {
      throw new IllegalArgumentException("A peer can finish only one call at a time");
    }
  }

  /// One outgoing message. Pass its sender separately to [Register#receive].
  public static final class Packet {
    private final int to;
    private final byte[] bytes;

    Packet(int to, byte[] bytes) {
      this.to = to;
      this.bytes = bytes.clone();
    }

    /// {@return destination peer number}
    public int to() {
      return to;
    }

    /// {@return a copy of the encoded message}
    public byte[] bytes() {
      return bytes.clone();
    }
  }
}
