package org.quorumkit.raft;

import com.google.errorprone.annotations.InlineMe;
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
/// Each change takes effect separately. Check membership after a timeout. The change can finish
/// after the caller stops waiting.
@NullMarked
public final class Leadership<S, C, R> extends Operations<S, C, R> {
  private final long term;

  Leadership(Engine<S, C, R> engine, long term) {
    super(engine);
    this.term = term;
  }

  /// The election term in which this handle was acquired.
  public long term() {
    return term;
  }

  @Override
  long expectedTerm() {
    return term;
  }

  /// Catch up a learner and wait for its final voter list to apply.
  public void addVoter(String learnerId, Duration timeout) throws InterruptedException {
    engine.change(term, learnerId, /* add= */ true, timeout);
  }

  /// Remove a voter and wait for the final configuration.
  public void removeVoter(String voterId, Duration timeout) throws InterruptedException {
    engine.change(term, voterId, /* add= */ false, timeout);
  }

  /// @deprecated Use [#addVoter].
  @InlineMe(replacement = "this.addVoter(learnerId, timeout)")
  @Deprecated
  public void add(String learnerId, Duration timeout) throws InterruptedException {
    addVoter(learnerId, timeout);
  }

  /// @deprecated Use [#removeVoter].
  @InlineMe(replacement = "this.removeVoter(voterId, timeout)")
  @Deprecated
  public void remove(String voterId, Duration timeout) throws InterruptedException {
    removeVoter(voterId, timeout);
  }

  /// Wait until this peer observes the target leading a later term.
  public void transferTo(String targetVoterId, Duration timeout) throws InterruptedException {
    engine.transfer(term, targetVoterId, timeout);
  }
}
