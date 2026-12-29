package org.quorumkit.sharding;

import java.math.BigInteger;
import java.util.List;
import org.jspecify.annotations.NullMarked;

/// Walk clockwise from `start` up to `stop`. Equal ends cover the whole ring.
///
/// @param start first key
/// @param stop exclusive end key
@NullMarked
public record Range(long start, long stop) {
  /// {@return whether the walk visits this key}
  ///
  /// @param key unsigned key to look up
  public boolean contains(long key) {
    return NativeRing.contains(this, key);
  }

  /// {@return whether the ranges share a key}
  ///
  /// @param other second range
  public boolean overlaps(Range other) {
    return NativeRing.overlaps(this, other);
  }

  /// {@return whether every key of this range lies in `outer`}
  ///
  /// @param outer range to check for coverage
  public boolean within(Range outer) {
    return NativeRing.within(this, outer);
  }

  /// {@return the number of keys, from one through `2^64`}
  public BigInteger width() {
    return NativeRing.width(this);
  }

  /// Split at an interior key. Each child gets at least one key.
  ///
  /// @param cut first key of the second child
  /// @return the two children in clockwise order
  /// @throws IllegalArgumentException if the cut lies outside the range or equals its start
  public List<Range> split(long cut) {
    return NativeRing.split(this, cut);
  }

  /// Join consecutive ranges. Joining both children restores their parent.
  ///
  /// @param next clockwise neighbor
  /// @return a range that covers both neighbors
  /// @throws IllegalArgumentException if the ranges overlap or leave a gap between them
  public Range join(Range next) {
    return NativeRing.join(this, next);
  }

  /// Divide the ring starting at key zero. Give one extra key to each of the first few rows until
  /// the remainder runs out.
  ///
  /// @param count number of rows, from one through `2^64`
  /// @param index unsigned zero-based row number
  /// @return the requested row's range
  /// @throws IllegalArgumentException if the count or index falls outside the partition
  public static Range partition(BigInteger count, long index) {
    return NativeRing.partition(count, index);
  }
}
