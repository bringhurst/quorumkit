package org.quorumkit.coordination;

import java.time.Duration;
import org.jspecify.annotations.NullMarked;

/// A lock elects an owner with an unnamed ticket. Each acquisition gets a new fence.
/// The resource must durably install the fence and check it with every effect. This protects
/// the next owner from a paused worker that wakes after its session expires.
///
/// ```
/// try (var turn = shop.lock("/printer").acquire(Duration.ofSeconds(5))) {
///   printer.install(turn.fence());
///   printer.print(turn.fence(), page);
/// }
/// ```
@NullMarked
public final class FencedLock {
  private final Election election;

  FencedLock(Election election) {
    this.election = election;
  }

  public Registration acquire(Duration timeout) throws InterruptedException {
    return election.campaign("", timeout);
  }
}
