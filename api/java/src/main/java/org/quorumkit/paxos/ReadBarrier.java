package org.quorumkit.paxos;

import org.jspecify.annotations.NullMarked;

/// The ticket from one call to [Replica#beginReadBarrier]. A takeover can change the ballot on a
/// vote. The marker keeps its original ticket. Use a new ticket for every new read.
///
/// @param group fixed group that owns the log
/// @param slot position the proposer asked for
/// @param ballot original ballot as an unsigned 64-bit number
@NullMarked
public record ReadBarrier(String group, long slot, long ballot) {
  /// Check that the ticket names a slot and a ballot.
  ///
  /// @param group name of this group
  /// @param slot position starting at one
  /// @param ballot original nonzero ballot
  public ReadBarrier {
    if (group.isBlank() || slot < 1 || ballot == 0) {
      throw new IllegalArgumentException("A read needs a group, slot and ballot");
    }
  }
}
