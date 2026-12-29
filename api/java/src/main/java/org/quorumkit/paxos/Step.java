package org.quorumkit.paxos;

import java.util.List;
import java.util.Optional;
import org.jspecify.annotations.NullMarked;

/// What left this peer after one event? Every outgoing promise and vote is already on disk.
///
/// @param <C> command type
/// @param <R> receipt type
/// @param submittedSlot slot assigned by this submission, or zero for another event
/// @param outgoing packets to deliver with this replica's authenticated identity
/// @param applied commands released in slot order, skipping no-ops
/// @param more call [Replica#retry] after sending this batch to continue the pass
/// @param startedRead ticket issued by this call to [Replica#beginReadBarrier], if any
/// @param barriers read markers applied in this step, including any recovered after a restart
@NullMarked
public record Step<C, R>(
    long submittedSlot,
    List<Packet> outgoing,
    List<Applied<C, R>> applied,
    boolean more,
    Optional<ReadBarrier> startedRead,
    List<ReadBarrier> barriers) {
  /// Take a snapshot of one event's results.
  ///
  /// @param submittedSlot slot assigned to the new command, or zero
  /// @param outgoing packets ready for delivery
  /// @param applied results released to the application
  /// @param more another batch is ready to send
  /// @param startedRead ticket issued in this step
  /// @param barriers markers applied in this step
  public Step(
      long submittedSlot,
      List<Packet> outgoing,
      List<Applied<C, R>> applied,
      boolean more,
      Optional<ReadBarrier> startedRead,
      List<ReadBarrier> barriers) {
    this.submittedSlot = submittedSlot;
    this.outgoing = List.copyOf(outgoing);
    this.applied = List.copyOf(applied);
    this.more = more;
    this.startedRead = startedRead;
    this.barriers = List.copyOf(barriers);
  }

  /// Record one batch without a read.
  ///
  /// @param submittedSlot slot assigned to the new command, or zero
  /// @param outgoing packets ready for delivery
  /// @param applied results released to the application
  /// @param more another batch is ready to send
  public Step(
      long submittedSlot, List<Packet> outgoing, List<Applied<C, R>> applied, boolean more) {
    this(submittedSlot, outgoing, applied, more, Optional.empty(), List.of());
  }

  /// Record one complete batch.
  ///
  /// @param submittedSlot slot assigned to the new command, or zero
  /// @param outgoing packets ready for delivery
  /// @param applied results released to the application
  public Step(long submittedSlot, List<Packet> outgoing, List<Applied<C, R>> applied) {
    this(submittedSlot, outgoing, applied, /* more= */ false);
  }

  /// One command and its receipt. A slot assignment can survive in a caller's memory after another
  /// leader chooses a different command. Match the request number too.
  ///
  /// @param <C> command type
  /// @param <R> receipt type
  /// @param slot position in the chosen log
  /// @param command value chosen in that slot
  /// @param result application result for that command
  public record Applied<C, R>(long slot, C command, R result) {}

  /// One message for the host to deliver.
  public static final class Packet {
    private final int to;
    private final byte[] bytes;

    /// Copy the encoded packet for delivery to one peer.
    ///
    /// @param to destination peer number
    /// @param bytes packet body
    public Packet(int to, byte[] bytes) {
      this.to = to;
      this.bytes = bytes.clone();
    }

    /// {@return destination peer number}
    public int to() {
      return to;
    }

    /// {@return a copy of the packet body to pass to the receiving replica}
    public byte[] bytes() {
      return bytes.clone();
    }
  }
}
