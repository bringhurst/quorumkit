package org.quorumkit.paxos.ring;

import java.util.List;
import org.jspecify.annotations.NullMarked;

/// Local progress. Compare ballot numbers with [Long#compareUnsigned].
///
/// @param promised highest ballot saved here, zero before the first promise
/// @param path voting and relay path saved with the promise
/// @param accepted last ballot in which this peer voted, zero before the first vote
/// @param promises number of replies collected while preparing here
/// @param delivered whether this handle has applied the winner
@NullMarked
public record Status(
    long promised, List<Integer> path, long accepted, int promises, boolean delivered) {
  /// Copy the path so a later ballot cannot change this observation.
  ///
  /// @param promised saved promise
  /// @param path pinned path
  /// @param accepted ballot of the saved vote
  /// @param promises number of replies so far
  /// @param delivered whether this handle applied the decision
  public Status(long promised, List<Integer> path, long accepted, int promises, boolean delivered) {
    this.promised = promised;
    this.path = List.copyOf(path);
    this.accepted = accepted;
    this.promises = promises;
    this.delivered = delivered;
  }
}
