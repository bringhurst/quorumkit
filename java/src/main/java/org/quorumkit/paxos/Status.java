package org.quorumkit.paxos;

import org.jspecify.annotations.NullMarked;

/// One local observation. Another peer may already have a higher ballot. Ballots use all 64 bits.
/// Use [Long#compareUnsigned] for ordering and [Long#toUnsignedString(long)] for display.
///
/// @param phase the proposer's current role
/// @param ballot active ballot, or zero for a follower
/// @param promised highest ballot saved on this peer's disk
/// @param delivered last slot applied since opening, including no-ops
@NullMarked
public record Status(Phase phase, long ballot, long promised, long delivered) {
  /// Progress through one attempt to lead the log.
  public enum Phase {
    /// Ready to answer other proposers.
    FOLLOWER,
    /// Gathering promises and the votes they report.
    PREPARING,
    /// Ready to assign slots to new commands.
    LEADER
  }
}
