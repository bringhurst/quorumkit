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
}
