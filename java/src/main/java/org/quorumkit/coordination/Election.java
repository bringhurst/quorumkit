package org.quorumkit.coordination;

import java.time.Duration;
import java.util.Optional;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.Codec;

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
  public Optional<Versioned<String>> leader() throws InterruptedException {
    var queue = candidates.list();
    return queue.isEmpty() ? Optional.empty() : queue.getFirst().find();
  }

  /// Publish the worker name, wait for the first position and withdraw on timeout.
  public Registration campaign(String worker, Duration timeout) throws InterruptedException {
    var remaining = session.deadline(timeout);
    var turn = candidates.register(worker);

    try {
      while (true) {
        var queue = candidates.list();
        int rank = queue.stream().map(Node::path).toList().indexOf(turn.path());
        if (rank == 0) {
          return turn;
        }

        if (rank < 0) {
          throw new IllegalStateException("Ticket disappeared");
        }

        try (var changes = queue.get(rank - 1).watch()) {
          while (changes.next(remaining.get()).current().isPresent()) {
            // Another path changed. Wait for this predecessor to leave.
          }
        }
      }
    } catch (RuntimeException | InterruptedException failure) {
      turn.close();
      throw failure;
    }
  }
}
