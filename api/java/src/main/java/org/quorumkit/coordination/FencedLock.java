package org.quorumkit.coordination;

import java.time.Duration;
import org.jspecify.annotations.NullMarked;

/// A lock elects an owner with an unnamed ticket. Each acquisition gets a new fence. The resource
/// must durably install the fence and check it with every effect. This protects the next owner from
/// a paused worker that wakes after its session expires.
///
/// ```
/// var printerLock = printSession.fencedLock("/printer");
///
/// try (var printerTicket = printerLock.acquire(Duration.ofSeconds(5))) {
///   // Wait for the printer to save the token before sending it any pages.
///   long token = printerTicket.fencingToken();
///   printer.installFence(token);
///   printer.print(token, almanacCover);
/// }
/// ```
@NullMarked
public final class FencedLock {
  private final Election election;

  FencedLock(Election election) {
    this.election = election;
  }

  /// Wait for the first place in the queue. Close the returned ticket to release the lock.
  ///
  /// @param timeout time for registration, queue reads and watches. Withdrawal can take another
  ///   round trip.
  /// @return the owner's ticket. Install its [Registration#fencingToken()] before the first write.
  /// @throws org.quorumkit.raft.RequestTimeoutException if the wait runs out of time
  /// @throws InterruptedException if interrupted while registering or waiting for ownership
  public Registration acquire(Duration timeout) throws InterruptedException {
    return election.campaign("", timeout);
  }
}
