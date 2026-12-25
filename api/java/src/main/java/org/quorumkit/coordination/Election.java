package org.quorumkit.coordination;

import java.time.Duration;
import java.util.Optional;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.machine.Codec;

/// Elect one application worker. The first live registration wins. Waiters watch their immediate
/// predecessor, then read the queue again. A worker keeps its place across a Raft election.
@NullMarked
public final class Election {
  private final Session session;
  private final Members<String> candidates;

  Election(Session session, String path) {
    this.session = session;
    candidates = session.members(path, Codec.utf8());
  }

  /// Look up the first ticket. Its owner can leave between listing and reading.
  ///
  /// @return the worker name and ticket version, or empty if the queue is empty or the first ticket
  ///   vanished
  /// @throws InterruptedException if interrupted while reading the queue or ticket
  public Optional<Versioned<String>> leader() throws InterruptedException {
    var queue = candidates.list();
    return queue.isEmpty() ? Optional.empty() : queue.getFirst().readIfPresent();
  }

  /// Publish the worker name and wait for the first position. The timeout covers registration,
  /// queue reads and watches. Withdrawing a ticket after a timeout can take another round trip.
  ///
  /// @param workerName value to publish under this session's ticket
  /// @param timeout time to reach the head of the queue
  /// @return the winning ticket. Close it to yield the position.
  /// @throws org.quorumkit.raft.RequestTimeoutException if the wait runs out of time
  /// @throws IllegalStateException if the ticket disappears or the session can no longer use it
  /// @throws InterruptedException if interrupted while registering or waiting for a predecessor
  public Registration campaign(String workerName, Duration timeout) throws InterruptedException {
    var deadline = session.deadline(timeout);
    var turn = candidates.register(workerName, deadline);

    try {
      while (true) {
        var queue = candidates.list(deadline);
        int rank = queue.stream().map(Node::path).toList().indexOf(turn.path());
        if (rank == 0 && turn.isLive(deadline)) {
          return turn;
        }

        if (rank <= 0) {
          throw new IllegalStateException("Ticket disappeared");
        }

        try (var changes = queue.get(rank - 1).watch()) {
          while (changes.next(deadline.remaining()).current().isPresent()) {
            // Another path changed. Wait for this predecessor to leave.
          }
        }
      }
    } catch (RuntimeException | InterruptedException failure) {
      try {
        turn.close();
      } catch (RuntimeException withdrawal) {
        failure.addSuppressed(withdrawal);
        session.abandon(failure);
      }

      throw failure;
    }
  }
}
