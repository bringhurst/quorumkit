package org.quorumkit.sharding;

import java.util.Objects;
import org.jspecify.annotations.NullMarked;

/// One assignment in a partition map.
///
/// @param range keys assigned together
/// @param group ID of the replica group that owns the range
/// @param generation assignment epoch for this range
@NullMarked
public record Row(Range range, long group, long generation) {
  /// Require a range even when this group owns the entire ring.
  public Row {
    Objects.requireNonNull(range);
  }

  /// Address a request to this assignment.
  ///
  /// @param term Raft term of the target group
  /// @return the route to send with the key
  public Route atTerm(long term) {
    return new Route(group, generation, term);
  }

  /// Check a request at the receiver. Order this check and the write together in the group log.
  ///
  /// @param key key on the request
  /// @param request route chosen by the sender
  /// @param term current Raft term at the receiver
  /// @param retired whether the group has committed a stop for this assignment
  /// @return whether the receiver still has authority to handle this request
  public boolean allows(long key, Route request, long term, boolean retired) {
    return NativeRing.allows(this, term, retired, key, request);
  }
}
