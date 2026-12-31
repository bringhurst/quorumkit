package org.quorumkit.paxos;

import java.util.OptionalLong;
import org.jspecify.annotations.NullMarked;

/// One local observation. Another peer may already have a higher ballot. Ballots use all 64 bits.
/// Use [Long#compareUnsigned] for ordering and [Long#toUnsignedString(long)] for display.
///
/// @param phase the proposer's current role
/// @param ballot active ballot, or zero for a follower
/// @param promised highest ballot saved on this peer's disk
/// @param delivered last slot applied, including no-ops and restored state
/// @param cut last slot covered by a saved checkpoint, or zero
/// @param lastOpen inclusive end of this voter's local window
/// @param checkpointBytes bytes of application state in the local checkpoint
/// @param issued highest slot issued by the leader, or the cut before its first proposal
@NullMarked
public record Status(
    Phase phase,
    long ballot,
    long promised,
    long delivered,
    long cut,
    long lastOpen,
    int checkpointBytes,
    OptionalLong issued) {
  /// A missing decision can hold back delivery while the leader fills later slots.
  ///
  /// @return slots left for commands and read markers, empty on a peer that cannot issue them
  public OptionalLong headroom() {
    return issued.isPresent()
        ? OptionalLong.of(lastOpen - issued.getAsLong())
        : OptionalLong.empty();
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
