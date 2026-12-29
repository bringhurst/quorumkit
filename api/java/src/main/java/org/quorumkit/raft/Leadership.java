package org.quorumkit.raft;

import java.time.Duration;
import java.util.Optional;
import org.jspecify.annotations.NullMarked;

/// Keep related work in one term. If this replica loses leadership and wins a later election, the
/// original handle can never submit in that later term.
///
/// ```
/// var leadership = replica.requireLeadership();
///
/// // Wait for D to apply the entry that gave it a vote.
/// var added = leadership.addVoter("d", Duration.ofMinutes(1));
/// var state = d.readAtLeast(added, Duration.ofSeconds(30));
/// ```
///
/// Each change takes effect separately. The position names its final voter entry. Compare the
/// group, term and index with the next [Membership] to catch a new election, a later voter change
/// or a snapshot covering the entry.
///
/// A change can finish after the caller stops waiting. The driver can also cancel catch-up before
/// the caller's deadline. Check [#readMembership] on the current leader after
/// [OutcomeUnknownException] or [InterruptedWriteException].
///
/// @param <S> state visible to readers
/// @param <C> command written to the log
/// @param <R> result of applying one command
@NullMarked
public final class Leadership<S, C, R> extends Operations<S, C, R> {
  private final long term;

  Leadership(Engine<S, C, R> engine, long term) {
    super(engine);
    this.term = term;
  }

  /// {@return the election term to which every operation on this handle belongs}
  public long term() {
    return term;
  }

  @Override
  long expectedTerm() {
    return term;
  }

  /// Confirm leadership with a quorum and read the applied voters. A joint change or a list still
  /// waiting for commit needs a new log entry. The leader reports any local target separately.
  ///
  /// ```
  /// var approved = leadership.readMembership(timeout);
  ///
  /// // Later, use the same view to promote a running learner.
  /// leadership.addVoterIfCurrent("d", approved, timeout);
  /// ```
  ///
  /// @param timeout total time for the quorum check and local application
  /// @return the applied membership and the leader's local target at the read
  /// @throws RejectedException if the term or voting rules change during the round
  /// @throws RequestTimeoutException if the read misses the deadline
  /// @throws InterruptedException if interrupted while waiting for a fresh view
  public Membership readMembership(Duration timeout) throws InterruptedException {
    return engine.readMembership(term, timeout);
  }

  /// Catch up a learner and wait for its final voter list to apply.
  ///
  /// @param learnerId ID of the running learner to catch up and promote
  /// @param timeout total time to wait for catch-up and both configuration entries
  /// @return the position of the final voter entry, ready for [Replica#readAtLeast]
  /// @throws RejectedException if the peer already votes, another change is in progress or this
  ///   handle has lost leadership
  /// @throws IllegalArgumentException if the proposed voter list is invalid
  /// @throws RequestTimeoutException if the deadline passes before the change starts
  /// @throws OutcomeUnknownException if the leader cannot confirm the final entry
  /// @throws InterruptedException if interrupted while waiting. A change in progress can still
  ///   commit.
  public CommitPosition addVoter(String learnerId, Duration timeout) throws InterruptedException {
    return engine.change(term, Optional.empty(), learnerId, /* add= */ true, timeout);
  }

  /// Promote a learner if the group still matches the approved view. Wait for the final list to
  /// apply. A snapshot can move the configuration index and invalidate the approval.
  ///
  /// @param learnerId ID of the running learner
  /// @param expected stable membership from [#readMembership]
  /// @param timeout total time for catch-up and both configuration entries
  /// @return the position of the final voter entry, ready for [Replica#readAtLeast]
  /// @throws StaleMembershipException if the approved view is stale or unstable
  /// @throws RejectedException if the peer already votes or the leader refuses the change
  /// @throws IllegalArgumentException if the proposed voter list is invalid
  /// @throws RequestTimeoutException if the deadline passes before admission
  /// @throws OutcomeUnknownException if the leader cannot confirm the final entry
  /// @throws InterruptedException on interruption, including [InterruptedWriteException] after
  ///   admission
  public CommitPosition addVoterIfCurrent(String learnerId, Membership expected, Duration timeout)
      throws InterruptedException {
    return engine.change(term, Optional.of(expected), learnerId, /* add= */ true, timeout);
  }

  /// Remove a voter and wait for the final configuration.
  ///
  /// @param voterId ID of the current voter to take out of the group
  /// @param timeout total time to wait for both configuration entries
  /// @return the position of the final voter entry, ready for [Replica#readAtLeast]
  /// @throws RejectedException if the peer is missing from the voter list, another change is in
  ///   progress or this handle has lost leadership
  /// @throws IllegalArgumentException if the proposed voter list is invalid
  /// @throws RequestTimeoutException if the deadline passes before the change starts
  /// @throws OutcomeUnknownException if the change may still finish. Check [#readMembership].
  /// @throws InterruptedException if interrupted while waiting. A change in progress can still
  ///   commit.
  public CommitPosition removeVoter(String voterId, Duration timeout) throws InterruptedException {
    return engine.change(term, Optional.empty(), voterId, /* add= */ false, timeout);
  }

  /// Remove a voter if the group still matches the approved view. Wait for the final list to apply.
  ///
  /// @param voterId ID of the voter to remove
  /// @param expected stable membership from [#readMembership]
  /// @param timeout total time for both configuration entries
  /// @return the position of the final voter entry, ready for [Replica#readAtLeast]
  /// @throws StaleMembershipException if the approved view is stale or unstable
  /// @throws RejectedException if the voter is missing or the leader refuses the change
  /// @throws IllegalArgumentException if the proposed voter list is invalid
  /// @throws RequestTimeoutException if the deadline passes before admission
  /// @throws OutcomeUnknownException if the change may still finish. Check [#readMembership].
  /// @throws InterruptedException on interruption, including [InterruptedWriteException] after
  ///   admission
  public CommitPosition removeVoterIfCurrent(String voterId, Membership expected, Duration timeout)
      throws InterruptedException {
    return engine.change(term, Optional.of(expected), voterId, /* add= */ false, timeout);
  }

  /// Wait until this peer observes the target leading a later term.
  ///
  /// @param targetVoterId peer to campaign for leadership
  /// @param timeout time to wait for the handoff and the new leader's first contact
  /// @throws IllegalArgumentException if the target is this peer or has an invalid name
  /// @throws RejectedException if this handle has lost leadership or the driver refuses the target
  /// @throws RequestTimeoutException if the target has yet to appear as leader at the deadline
  /// @throws InterruptedException if interrupted while waiting. The election can continue.
  public void transferTo(String targetVoterId, Duration timeout) throws InterruptedException {
    engine.transfer(term, targetVoterId, timeout);
  }
}
