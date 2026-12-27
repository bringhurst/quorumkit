package org.quorumkit.raft;

import org.jspecify.annotations.NullMarked;

/// A receipt for a committed entry. Pass it to [Replica#readAtLeast] on another member of this
/// group. Give a replacement group a fresh name so old receipts cannot cross histories.
@NullMarked
public final class CommitPosition {
  private final String group;
  private final long term;
  private final long index;

  CommitPosition(String group, long term, long index) {
    this.group = group;
    this.term = term;
    this.index = index;
  }

  /// {@return the group whose log contains this entry}
  public String group() {
    return group;
  }

  /// {@return the term in which the leader wrote this entry}
  public long term() {
    return term;
  }

  /// {@return the index in this group's log, counting configuration entries and no-ops}
  public long index() {
    return index;
  }
}
