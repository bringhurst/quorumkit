package org.quorumkit.raft;

import java.util.List;
import java.util.Optional;
import org.jspecify.annotations.NullMarked;

/// The voter lists at one point in the applied log. Get a fresh view with
/// [Leadership#readMembership]. Keep it with the proposed change while waiting for approval. The
/// leader checks the group, term, configuration index and voters when the change starts.
///
/// A leader can already have the final list on disk while the applied configuration still needs
/// both majorities. During catch-up, a learner appears only in the leader's local target. A new
/// leader can drop that target.
///
/// @param group name of the Raft group
/// @param term leader term at the read
/// @param appliedIndex last entry applied at the read
/// @param configurationIndex index of the applied voter entry or a snapshot covering it, zero for
///   the initial list before any snapshot
/// @param voters applied voters, the new side during a joint change
/// @param oldVoters previous voters during a joint change, empty with a single list
/// @param target the leader's intended list during a change
@NullMarked
public record Membership(
    String group,
    long term,
    long appliedIndex,
    long configurationIndex,
    List<String> voters,
    List<String> oldVoters,
    Optional<List<String>> target) {
  /// Copy a saved observation. Only a new read contacts the group.
  ///
  /// @throws IllegalArgumentException for an invalid name, term, log position or voter list
  @SuppressWarnings("Var") // Copy the lists before assigning the record fields.
  public Membership {
    Raft.id(group);
    if (term <= 0
        || appliedIndex <= 0
        || configurationIndex < 0
        || configurationIndex > appliedIndex) {
      throw new IllegalArgumentException("Expected a leader term and an applied configuration");
    }

    voters = List.copyOf(voters);
    oldVoters = List.copyOf(oldVoters);
    target = target.map(List::copyOf);

    Raft.checkVoters(voters);
    if (!oldVoters.isEmpty()) {
      Raft.checkVoters(oldVoters);
    }

    target.ifPresent(Raft::checkVoters);
  }

  /// {@return true for a single applied voter list with no change in progress}
  public boolean stable() {
    return oldVoters.isEmpty() && target.isEmpty();
  }
}
