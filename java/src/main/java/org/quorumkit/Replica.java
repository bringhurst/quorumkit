package org.quorumkit;

import java.time.Duration;
import org.jspecify.annotations.NullMarked;

/// One peer in a Raft group. Live replicas accept concurrent calls from platform and virtual
/// threads. Use try-with-resources to release the store and transport registration.
///
/// When the next read goes to a nearby follower, pass along the write receipt:
///
/// ```
/// var order = leader.submitWithPosition("Steve");
/// var state = follower.readAtLeast(order.position(), Duration.ofSeconds(2));
/// ```
///
/// The follower may have applied later orders too. Use [#read()] on the leader when the
/// caller needs a linearizable answer.
@NullMarked
public final class Replica<S, C, R> extends Operations<S, C, R> implements AutoCloseable {
  Replica(Engine<S, C, R> engine) {
    super(engine);
  }

  @Override
  long expectedTerm() {
    return engine.leaderTerm();
  }

  public String localPeer() {
    return engine.config.peer;
  }

  public Status status() {
    return engine.status();
  }

  /// Read the last published local state. It may be stale.
  public S readLocal() {
    return engine.local();
  }

  /// Wait for local application through the receipt, including recovery from a snapshot.
  public S readAtLeast(CommitPosition position, Duration timeout) throws InterruptedException {
    return engine.readAtLeast(position, timeout);
  }

  /// Wait for local progress after a status sample. A watch can sample the index before reading,
  /// wait here if the value is unchanged and then repeat its quorum read.
  public void awaitAppliedAfter(long index, Duration timeout) throws InterruptedException {
    engine.awaitIndex(Math.incrementExact(index), timeout);
  }

  /// Fail immediately with [NotLeaderException] if this peer cannot lead now.
  public Leadership<S, C, R> requireLeadership() {
    return new Leadership<>(engine, expectedTerm());
  }

  /// Wait for this peer to lead. A different peer winning the election leaves this call waiting.
  public Leadership<S, C, R> awaitLeadership(Duration timeout) throws InterruptedException {
    return new Leadership<>(engine, engine.awaitLeader(timeout));
  }

  /// Save the current state and compact the log through its applied index.
  public void snapshot() throws InterruptedException {
    engine.snapshot();
  }

  /// Release local resources. Membership changes go through [Leadership#remove].
  @Override
  public void close() {
    engine.close();
  }
}
