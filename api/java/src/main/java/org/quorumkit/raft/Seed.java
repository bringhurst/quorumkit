package org.quorumkit.raft;

import java.nio.file.Path;
import java.util.HexFormat;
import java.util.Objects;
import java.util.function.BiPredicate;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.internal.NativeHandle;
import org.quorumkit.machine.StateMachine;

/// The operator fenced the old group and approved a new group with A as its first voter. The worker
/// left the verified book on A. Can A reopen it with the archive offline?
///
/// @param workspace private directory reserved for this recovery
/// @param owner recovery owner from the approval
/// @param generation positive fencing generation of the owner
/// @param decision 64-byte decision digest in hex from the independent ticket
/// @param group new group name
/// @param local first voter in the approved roster
/// @param workspaceBytes space limit for the workspace in bytes
/// @param reserveBytes bytes to leave free on the volume
@NullMarked
public record Seed(
    Path workspace,
    String owner,
    long generation,
    String decision,
    String group,
    String local,
    long workspaceBytes,
    long reserveBytes) {
  /// Check the independent ticket and local limits before opening the workspace.
  public Seed {
    Raft.id(owner);
    Raft.id(group);
    Raft.id(local);
    if (workspace.toString().isEmpty()
        || generation <= 0
        || workspaceBytes <= 0
        || reserveBytes <= 0) {
      throw new IllegalArgumentException(
          "Check the recovery workspace, generation and space limits");
    }
    if (decision.length() != 128 || !decision.chars().allMatch(HexFormat::isHexDigit)) {
      throw new IllegalArgumentException("Expected a 64-byte recovery decision in hex");
    }
  }

  /// Choose the operation after inspecting the recovery decision and store.
  public enum Mode {
    /// Start with a fresh target.
    CREATE,
    /// Continue the same recorded import.
    RESUME
  }

  /// Each check receives a separate decode of the application book.
  public enum Check {
    /// Verified copy of the old book.
    SOURCE,
    /// Image from ordinary recovery of the new voter.
    REOPENED
  }

  /// The two positions belong to separate histories.
  ///
  /// @param source last included position from the old group
  /// @param target first snapshot in the new group
  public record Receipt(CommitPosition source, CommitPosition target) {}

  private byte[] request(String format) {
    var digest = HexFormat.of().parseHex(decision);
    return new NativeDriver.Request()
        .text(workspace.toString())
        .text(owner)
        .number(generation)
        .count(digest.length)
        .payload(digest)
        .text(group)
        .text(local)
        .text(format)
        .number(workspaceBytes)
        .number(reserveBytes)
        .toByteArray();
  }

  private static CommitPosition position(NativeDriver.Cursor input) {
    return new CommitPosition(input.text(), input.number(), input.number());
  }

  /// Build one isolated voter on a platform thread. Check the state and saved results each time.
  /// After success, reopen `workspace/seed` as an existing voter. Keep clients and effects off
  /// through both learner promotions, failover and application reconciliation.
  ///
  /// @param <S> application state type
  /// @param mode start or resume the approved import
  /// @param machine application with the enrolled snapshot codec
  /// @param verify return true only for a complete book with the approved results
  /// @return the two cuts after publication
  /// @throws UnsupportedOperationException if the SDK lacks backup support
  /// @throws IllegalArgumentException if the application lacks a snapshot codec
  /// @throws IllegalStateException if a check fails or the store needs inspection
  public <S> Receipt restoreSeed(
      Mode mode, StateMachine<S, ?, ?> machine, BiPredicate<Check, S> verify) {
    Objects.requireNonNull(mode);
    Objects.requireNonNull(verify);
    var format =
        machine
            .snapshotFormat()
            .map(Raft::id)
            .orElseThrow(() -> new IllegalArgumentException("Expected a snapshot codec"));
    var codec = machine.snapshots().orElseThrow();

    // Each downcall copies the reply before any application code runs. An exception closes the
    // import without publishing a voter or authorizing another creation.
    try (var job = NativeHandle.raftSeed()) {
      var source = new NativeDriver.Cursor(job.call(0, 0, request(format)));
      if (!verify.test(Check.SOURCE, codec.decode(source.snapshot()))) {
        throw new IllegalStateException("Application refused the recovery source");
      }

      var candidate =
          new NativeDriver.Cursor(job.call(1, mode == Mode.CREATE ? 1 : 2, new byte[0]));
      if (!verify.test(Check.REOPENED, codec.decode(candidate.snapshot()))) {
        throw new IllegalStateException("Application refused the reopened seed");
      }

      var result = new NativeDriver.Cursor(job.call(2, 0, new byte[0]));
      var receipt = new Receipt(position(result), position(result));
      result.end();
      return receipt;
    }
  }
}
