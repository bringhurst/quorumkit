package org.quorumkit.paxos;

import static java.nio.charset.StandardCharsets.US_ASCII;

import java.util.regex.Pattern;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.internal.NativeHandle;
import org.quorumkit.machine.StateMachine;

/// A worker pins the fee book through slot 1. A later checkpoint through slot 2 can replace the
/// published book while the worker still owns the first one. Close the pin after copying the bytes.
/// The original voter needs its own journal on restart.
@NullMarked
public final class CheckpointCopy implements AutoCloseable {
  // Match the native policy header. Two sets of 64 masks, the group and format names,
  // the instance, slot numbers, framing and checksum fit in 2 KiB.
  private static final int MAX_RECORD_BYTES = Paxos.MAX_STATE_BYTES + 2048;
  private static final int READ_BOOK = 11;
  private static final Pattern INSTANCE = Pattern.compile("[a-z0-9_-]{1,128}");

  private final long cut;
  private final NativeHandle.PinnedBook book;

  CheckpointCopy(NativeHandle owner, long cut) {
    this.cut = cut;
    book = owner.pinBook(cut);
  }

  /// {@return the last applied slot included in this copy}
  public long cut() {
    return cut;
  }

  private static byte[] instanceBytes(String instance) {
    if (!INSTANCE.matcher(instance).matches()) {
      throw new IllegalArgumentException("Invalid Paxos archive instance");
    }
    return instance.getBytes(US_ASCII);
  }

  /// Encode one independent copy. The application certifies which results remain in the checkpoint.
  /// Protect these bytes and the enrollment separately for remote storage.
  ///
  /// @param instance unique name of this group lifetime, 1 to 128 lowercase ASCII letters, digits,
  ///   hyphens or underscores
  /// @param resultsFrom first slot with saved results, inclusive
  /// @return the portable application record, including the fixed voting policy
  /// @throws IllegalArgumentException for an invalid instance or receipt range
  /// @throws IllegalStateException after close
  public byte[] encode(String instance, long resultsFrom) {
    if (resultsFrom < 1 || resultsFrom > cut) {
      throw new IllegalArgumentException("Invalid Paxos result coverage");
    }
    return book.encode(instanceBytes(instance), resultsFrom);
  }

  /// Offline application data. Check the retry table before counting this recovery point.
  ///
  /// @param <S> application state type
  /// @param cut last slot in the book
  /// @param resultsFrom first slot whose results the application promises through the cut
  /// @param state decoded private state
  public record SavedBook<S>(long cut, long resultsFrom, S state) {}

  /// Check the instance, group, voting policy, format and checksum before calling the state codec.
  /// Run on a platform thread. No voter or journal is opened.
  ///
  /// @param <S> application state type
  /// @param group original group and policy
  /// @param instance expected group lifetime
  /// @param record complete application record
  /// @param machine application with the original state codec
  /// @return private state with its slot and result coverage
  /// @throws IllegalArgumentException for a missing codec or invalid input
  /// @throws IllegalStateException for a damaged or foreign record
  public static <S> SavedBook<S> read(
      PaxosGroup group, String instance, byte[] record, StateMachine<S, ?, ?> machine) {
    if (record.length > MAX_RECORD_BYTES
        || group.checkpointFormat().isEmpty()
        || !group.checkpointFormat().equals(machine.snapshotFormat())) {
      throw new IllegalArgumentException("Check the group, checkpoint format and record size");
    }
    var input = Header.book(group, instanceBytes(instance), record);
    try (var reader = NativeHandle.paxos()) {
      var checked = reader.call(READ_BOOK, group instanceof VotingSets ? 1 : 0, input);
      long cut = checked.getLong();
      long first = checked.getLong();
      var bytes = new byte[checked.remaining()];
      checked.get(bytes);
      return new SavedBook<>(cut, first, machine.snapshots().orElseThrow().decode(bytes));
    }
  }

  /// Release the independent image on the worker or owner thread.
  @Override
  public void close() {
    book.close();
  }
}
