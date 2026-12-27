package org.quorumkit.raft;

import java.util.List;
import java.util.Optional;
import org.jspecify.annotations.NullMarked;

/// A local observation for diagnostics. A leader first commits a no-op in its own term. Once it
/// applies that entry, [#leaderReady()] becomes true. Use [Replica#requireLeadership()] to tie a
/// request to that term. The voter lists here can include entries still waiting for commit. Read
/// the applied lists with [Leadership#readMembership].
///
/// @param role local role in the current term
/// @param term latest term known to this peer
/// @param knownLeader last leader ID observed in this term, if any
/// @param lastIndex last local log index, including entries that may never commit
/// @param commitIndex highest log index known to have committed
/// @param appliedIndex highest log index applied locally
/// @param snapshotIndex last log index covered by the local snapshot
/// @param configurationIndex index of the latest voter entry on disk or a snapshot covering it
/// @param leaderReady whether this leader has applied its opening entry
/// @param changingVoters whether a membership change is underway
/// @param transferring whether this leader is handing leadership to another voter
/// @param voters current voter IDs
/// @param oldVoters previous voter IDs during a joint configuration
@NullMarked
public record Status(
    Role role,
    long term,
    Optional<String> knownLeader,
    long lastIndex,
    long commitIndex,
    long appliedIndex,
    long snapshotIndex,
    long configurationIndex,
    boolean leaderReady,
    boolean changingVoters,
    boolean transferring,
    List<String> voters,
    List<String> oldVoters) {
  /// Capture both voter lists so a later membership change cannot alter this observation.
  @SuppressWarnings("Var") // A compact constructor copies the lists before the fields are assigned.
  public Status {
    voters = List.copyOf(voters);
    oldVoters = List.copyOf(oldVoters);
  }

  /// This peer's role in the current term. Check [Status#voters()] for voting rights.
  public enum Role {
    /// Receives entries from the leader. Learners also start here.
    FOLLOWER,
    /// Asks voters to elect this peer.
    CANDIDATE,
    /// Replicates entries. [Status#leaderReady()] reports progress on the opening entry.
    LEADER
  }
}
