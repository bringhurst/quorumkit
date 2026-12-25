package org.quorumkit.abd;

import org.jspecify.annotations.NullMarked;

/// Which name is newer? Compare counters first. The writer number breaks a tie.
///
/// @param counter version number, zero for the initial value
/// @param writer peer that reserved the number, zero for the initial value
@NullMarked
public record Tag(long counter, int writer) implements Comparable<Tag> {
  /// Compare two tags from one register.
  ///
  /// @param other tag from the same group
  /// @return a negative number for an older pair, zero for the same tag or a positive number for a
  ///   newer pair
  @Override
  public int compareTo(Tag other) {
    int order = Long.compare(counter, other.counter);
    return order == 0 ? Integer.compare(writer, other.writer) : order;
  }
}
