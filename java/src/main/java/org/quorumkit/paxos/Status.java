package org.quorumkit.paxos;

import org.jspecify.annotations.NullMarked;

/// One local observation. Another peer may already have a higher ballot. Ballots use all 64 bits.
/// Use [Long#compareUnsigned] for ordering and [Long#toUnsignedString(long)] for display.
///
/// @param phase the proposer's current role
/// @param ballot active ballot, or zero for a follower
/// @param promised highest ballot saved on this peer's disk
/// @param delivered last slot applied, including no-ops and restored state
/// @param cut last slot covered by a saved checkpoint, or zero
@NullMarked
public record Status(Phase phase, long ballot, long promised, long delivered, long cut) {
  /// Describe a full log.
  ///
  /// @param phase current role
  /// @param ballot current proposal ballot or zero
  /// @param promised highest promise on disk
  /// @param delivered last applied slot
  public Status(Phase phase, long ballot, long promised, long delivered) {
    this(phase, ballot, promised, delivered, 0);
  }

  /// Progress through one attempt to lead the log.
  public enum Phase {
    /// Ready to answer other proposers.
    FOLLOWER,
    /// Gathering promises or copying the checkpoint named by a prepare quorum.
    PREPARING,
    /// Ready to assign slots to new commands.
    LEADER
  }
}
