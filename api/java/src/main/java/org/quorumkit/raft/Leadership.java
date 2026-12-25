package org.quorumkit.raft;

import java.time.Duration;
import org.jspecify.annotations.NullMarked;

/// Keep related work in one term. If this replica loses leadership and wins a later election, the
/// original handle can never submit in that later term.
///
/// ```
/// var leadership = replica.requireLeadership();
///
/// // Let D catch up before we take B out of service.
/// leadership.addVoter("d", Duration.ofMinutes(1));
/// leadership.removeVoter("b", Duration.ofSeconds(30));
/// ```
///
/// Each change takes effect separately. Check membership after [OutcomeUnknownException] or
/// [InterruptedWriteException]. The change can finish after the caller stops waiting.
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

  /// Catch up a learner and wait for its final voter list to apply.
  ///
  /// @param learnerId ID of the running learner to catch up and promote
  /// @param timeout total time to wait for catch-up and both configuration entries
  /// @throws RejectedException if the peer already votes, another change is in progress or this
  ///   handle has lost leadership
  /// @throws IllegalArgumentException if the proposed voter list is invalid
  /// @throws RequestTimeoutException if the deadline passes before the change starts
  /// @throws OutcomeUnknownException if the change may still finish. Check [Replica#status()]
  ///   before trying again.
  /// @throws InterruptedException if interrupted while waiting. A change in progress can still
  ///   commit.
  public void addVoter(String learnerId, Duration timeout) throws InterruptedException {
    engine.change(term, learnerId, /* add= */ true, timeout);
  }

  /// Remove a voter and wait for the final configuration.
  ///
  /// @param voterId ID of the current voter to take out of the group
  /// @param timeout total time to wait for both configuration entries
  /// @throws RejectedException if the peer is missing from the voter list, another change is in
  ///   progress or this handle has lost leadership
  /// @throws IllegalArgumentException if the proposed voter list is invalid
  /// @throws RequestTimeoutException if the deadline passes before the change starts
  /// @throws OutcomeUnknownException if the change may still finish. Check [Replica#status()]
  ///   before trying again.
  /// @throws InterruptedException if interrupted while waiting. A change in progress can still
  ///   commit.
  public void removeVoter(String voterId, Duration timeout) throws InterruptedException {
    engine.change(term, voterId, /* add= */ false, timeout);
  }

  /// Wait until this peer observes the target leading a later term.
  ///
  /// @param targetVoterId peer to campaign for leadership
  /// @param timeout time to wait for the handoff and the new leader's first contact
  /// @throws RejectedException if this handle has lost leadership or the driver refuses the target
  /// @throws RequestTimeoutException if the target has yet to appear as leader at the deadline
  /// @throws InterruptedException if interrupted while waiting. The election can continue.
  public void transferTo(String targetVoterId, Duration timeout) throws InterruptedException {
    engine.transfer(term, targetVoterId, timeout);
  }
}
