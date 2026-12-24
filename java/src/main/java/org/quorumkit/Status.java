package org.quorumkit;

import java.util.List;
import java.util.Optional;
import org.jspecify.annotations.NullMarked;

/// A local observation for diagnostics. A leader first commits a no-op in its own term. Once it
/// applies that entry, [#leaderReady()] becomes true. Use [Replica#requireLeadership()] to tie a
/// request to that term.
// Copy the lists in the compact constructor. Keep Guava types out of the public API.
@NullMarked
@SuppressWarnings({"Var", "ImmutableMemberCollection"})
public record Status(
    Role role,
    long term,
    Optional<String> knownLeader,
    long lastIndex,
    long committed,
    long applied,
    long snapshotIndex,
    long configurationIndex,
    boolean leaderReady,
    boolean changingVoters,
    boolean transferring,
    List<String> voters,
    List<String> oldVoters) {
  public Status {
    voters = List.copyOf(voters);
    oldVoters = List.copyOf(oldVoters);
  }

  /// A candidate asks for votes. A leader sends entries to followers.
  public enum Role {
    FOLLOWER,
    CANDIDATE,
    LEADER
  }
}
