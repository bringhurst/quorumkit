package org.quorumkit.raft;

import org.jspecify.annotations.NullMarked;

/// A committed entry in one group's log. Pass the position to [Replica#readAtLeast] on any voter in
/// the group. A new history needs a fresh group name.
///
/// @param group the group that committed the entry
/// @param term the term in which the leader wrote the entry
/// @param index one-based index in the group, counting voter changes and no-ops
@NullMarked
public record CommitPosition(String group, long term, long index) {
  /// Copy a position from a trusted reply to a command or voter change. A proposal can still be
  /// lost. A snapshot covers earlier commits without keeping each entry's term.
  ///
  /// @throws IllegalArgumentException for an invalid group or a nonpositive term or index
  public CommitPosition {
    Raft.id(group);
    if (term <= 0 || index <= 0) {
      throw new IllegalArgumentException("Use a positive Raft term and index");
    }
  }
}
