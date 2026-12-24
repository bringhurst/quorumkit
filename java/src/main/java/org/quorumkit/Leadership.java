package org.quorumkit;

import java.time.Duration;
import org.jspecify.annotations.NullMarked;

/// Keep related work in one term. If this replica loses leadership and wins a later election, the
/// original handle can never submit in that later term.
///
/// ```
/// var leader = replica.requireLeadership();
/// leader.add("d", Duration.ofMinutes(1));
/// leader.remove("b", Duration.ofSeconds(30));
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

  public long term() {
    return term;
  }

  @Override
  long expectedTerm() {
    return term;
  }

  /// Catch up a learner and wait for its final voter list to apply.
  public void add(String peer, Duration timeout) throws InterruptedException {
    engine.change(term, peer, /* add= */ true, timeout);
  }

  /// Remove a voter and wait for the final configuration.
  public void remove(String peer, Duration timeout) throws InterruptedException {
    engine.change(term, peer, /* add= */ false, timeout);
  }

  /// Wait until this peer observes the target leading a later term.
  public void transferTo(String peer, Duration timeout) throws InterruptedException {
    engine.transfer(term, peer, timeout);
  }
}
