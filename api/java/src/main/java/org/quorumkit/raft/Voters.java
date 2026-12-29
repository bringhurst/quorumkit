package org.quorumkit.raft;

import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.Set;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.internal.NativeHandle;

/// Could a proposed group keep recording edits if another voter went offline? Try each joint change
/// and the final list. With C down, A, B and D must all vote during the four-voter stage. See the
/// [Raft paper](https://raft.github.io/raft.pdf), section 6.
///
/// ```
/// var three = List.of("a", "b", "c");
/// var four = List.of("a", "b", "c", "d");
/// var up = Set.of("a", "b", "d");
///
/// boolean during = Voters.joint(three, four).canLose(up, 1); // false
/// boolean after = Voters.stable(List.of("a", "b", "d")).canLose(up, 1); // true
/// ```
///
/// This calculation contacts no replica. Ask the leader for [Leadership#readMembership] to learn
/// which lists the group has applied.
@NullMarked
public final class Voters {
  private final long[] voters;
  private final long[] oldVoters;
  private final Map<String, Long> numbers;

  private Voters(List<String> current, List<String> previous) {
    // Use one table so a peer on both lists gets the same number on each side.
    var ids = new HashMap<String, Long>();
    voters = number(current, ids);
    oldVoters = number(previous, ids);
    numbers = Map.copyOf(ids);
  }

  private static long[] number(List<String> peers, Map<String, Long> ids) {
    return peers.stream()
        .mapToLong(peer -> ids.computeIfAbsent(peer, ignored -> (long) ids.size()))
        .toArray();
  }

  private static List<String> checked(List<String> voters) {
    var copy = List.copyOf(voters);
    Raft.checkVoters(copy);
    return copy;
  }

  /// Try a single voter list.
  ///
  /// @param voters 1 to 512 distinct peer IDs
  /// @return a configuration that needs one majority
  /// @throws IllegalArgumentException for an invalid voter list
  public static Voters stable(List<String> voters) {
    return new Voters(checked(voters), List.of());
  }

  /// Try a change that needs both majorities. A peer on both lists counts once on each.
  ///
  /// @param before 1 to 512 distinct peer IDs before the change
  /// @param after 1 to 512 distinct peer IDs after the change
  /// @return the joint configuration
  /// @throws IllegalArgumentException for an invalid voter list
  public static Voters joint(List<String> before, List<String> after) {
    return new Voters(checked(after), checked(before));
  }

  /// Can the remaining voters still form a quorum after any `losses` more peers go offline? Assume
  /// the surviving peers can communicate and vote. This check grants no votes.
  ///
  /// @param available peer IDs expected to be available. IDs outside the lists have no effect.
  /// @param losses number of additional failures to try. Zero checks the peers on hand.
  /// @return whether every such outage leaves a majority on each list. False includes native
  ///   runtime setup failure.
  /// @throws IllegalArgumentException for a negative failure count
  public boolean canLose(Set<String> available, int losses) {
    if (losses < 0) {
      throw new IllegalArgumentException("Expected a nonnegative failure count");
    }

    var up = Set.copyOf(available);
    var peers =
        numbers.entrySet().stream()
            .filter(entry -> up.contains(entry.getKey()))
            .mapToLong(Map.Entry::getValue)
            .toArray();

    return NativeHandle.raftCanLose(voters, oldVoters, peers, losses);
  }
}
