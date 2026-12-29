package org.quorumkit.paxos;

import com.google.errorprone.annotations.Var;
import java.util.ArrayList;
import java.util.List;
import java.util.Optional;
import org.jspecify.annotations.NullMarked;

/// What if A and D share a power cord? With ABC upstairs and DEF downstairs, prepare with either
/// floor and choose with AD, BE or CF. Losing AD leaves two columns and no complete floor. See
/// Flexible Paxos, section 4.3, figure 3b.
///
/// Use [#voters] to name each set. List only the smallest sets that suffice. More replies always
/// work. Every prepare set must meet every accept set. The constructor copies the lists and sorts
/// them by unsigned mask so every peer stores the same policy.
///
/// @param group unique name for this fixed group and log
/// @param size number of peers, from 1 through 64
/// @param prepares 1 to 64 sets of peers who can prepare a ballot
/// @param accepts 1 to 64 sets of peers who can choose a command
/// @param checkpointFormat name of the saved state format, empty for a full log
@NullMarked
public record VotingSets(
    String group,
    int size,
    List<Long> prepares,
    List<Long> accepts,
    Optional<String> checkpointFormat)
    implements PaxosGroup {
  /// Start with a full log.
  ///
  /// @param group unique name for this fixed group and log
  /// @param size number of peers
  /// @param prepares minimal sets for prepare
  /// @param accepts minimal sets for accept
  public VotingSets(String group, int size, List<Long> prepares, List<Long> accepts) {
    this(group, size, prepares, accepts, Optional.empty());
  }

  /// Check both tables before opening any stores.
  ///
  /// @param group nonblank UTF-8 name for the group
  /// @param size number of peers
  /// @param prepares minimal sets for prepare
  /// @param accepts minimal sets for accept
  /// @param checkpointFormat name of the saved state format, empty for a full log
  /// @throws IllegalArgumentException for a bad name, size, set or cross-phase intersection
  public VotingSets(
      String group,
      int size,
      List<Long> prepares,
      List<Long> accepts,
      Optional<String> checkpointFormat) {
    Header.check(group, size, checkpointFormat);
    this.group = group;
    this.size = size;
    this.checkpointFormat = checkpointFormat;
    this.prepares = List.copyOf(minimal(size, prepares));
    this.accepts = List.copyOf(minimal(size, accepts));

    for (long row : this.prepares) {
      for (long column : this.accepts) {
        if ((row & column) == 0) {
          throw new IllegalArgumentException("A prepare could miss every vote for a command");
        }
      }
    }
  }

  private static List<Long> minimal(int size, List<Long> masks) {
    if (masks.isEmpty() || masks.size() > 64) {
      throw new IllegalArgumentException("Choose 1 to 64 voting sets per phase");
    }

    var sorted = new ArrayList<>(masks);
    sorted.sort(Long::compareUnsigned);

    for (int i = 0; i < sorted.size(); i++) {
      long mask = sorted.get(i);
      if (mask == 0 || (size < 64 && (mask >>> size) != 0)) {
        throw new IllegalArgumentException("Choose a nonempty set of peers in the group");
      }

      // Every subset comes first in unsigned order.
      for (int j = 0; j < i; j++) {
        long earlier = sorted.get(j);
        if ((earlier & mask) == earlier) {
          throw new IllegalArgumentException("Omit duplicate voting sets and supersets");
        }
      }
    }
    return sorted;
  }

  /// Put one bit per peer in a voting set. Peer zero gets the low bit. Peer 63 gets the sign bit.
  ///
  /// @param peers distinct peer numbers from 0 through 63
  /// @return a mask for one prepare or accept set
  /// @throws IllegalArgumentException for an empty set, a repeated peer or an invalid peer number
  public static long voters(int... peers) {
    if (peers.length == 0) {
      throw new IllegalArgumentException("Choose at least one voter");
    }

    @Var long mask = 0;
    for (int peer : peers) {
      if (peer < 0 || peer >= 64 || (mask & (1L << peer)) != 0) {
        throw new IllegalArgumentException("Choose distinct peer numbers from 0 through 63");
      }
      mask |= 1L << peer;
    }
    return mask;
  }

  @Override
  public VotingSets withCheckpoints(String format) {
    return new VotingSets(group, size, prepares, accepts, Optional.of(format));
  }
}
