package org.quorumkit.coordination;

import java.time.Duration;
import java.util.List;
import java.util.Optional;
import java.util.concurrent.atomic.AtomicReference;
import java.util.function.LongSupplier;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.Codec;
import org.quorumkit.coordination.Tree.Action;
import org.quorumkit.coordination.Tree.Command;
import org.quorumkit.coordination.Tree.Edit;
import org.quorumkit.coordination.Tree.Reply;
import org.quorumkit.coordination.Tree.Result;

/// One session owns its temporary nodes and serializes mutations. A lost reply suspends writes.
/// [#resume()] resends the same request number and recovers its receipt. A session can have at most
/// one such request. Close a session when its work ends so waiters can proceed immediately.
@NullMarked
public final class Session implements AutoCloseable {
  /// Only a suspended session can resume. Expiry and close end the session.
  public enum State {
    CONNECTED,
    SUSPENDED,
    EXPIRED,
    CLOSED
  }

  static final Duration TIMEOUT = Duration.ofSeconds(5);
  private final Coordination.Endpoint endpoint;
  private final long id;
  private final LongSupplier nowMillis;
  private final AtomicReference<State> state = new AtomicReference<>(State.CONNECTED);
  private Optional<Command> pending = Optional.empty();
  private long sequence;

  Session(Coordination.Endpoint endpoint, long id, LongSupplier nowMillis) {
    this.endpoint = endpoint;
    this.id = id;
    this.nowMillis = nowMillis;
  }

  Deadline deadline(Duration timeout) {
    return Deadline.after(nowMillis, timeout);
  }

  public State state() {
    return state.get();
  }

  /// Describe a path. The first operation on the handle contacts the service.
  public <T> Node<T> node(String path, Codec<T> codec) {
    return new Node<>(this, path, codec);
  }

  public Transaction transaction() {
    return new Transaction(this);
  }

  public FencedLock lock(String path) {
    return new FencedLock(election(path));
  }

  public Election election(String path) {
    return new Election(this, path);
  }

  public Counter counter(String path) {
    return new Counter(node(path, Codec.int64()));
  }

  public <T> Members<T> members(String path, Codec<T> codec) {
    return new Members<>(this, path, codec);
  }

  private void requireConnected() {
    if (state.get() != State.CONNECTED) {
      throw new IllegalStateException("Session is " + state.get());
    }
  }

  private Reply exchange(Command command, Duration timeout) throws InterruptedException {
    var reply = Coordination.call(endpoint, command, timeout);
    if (reply.result() == Result.EXPIRED || reply.result() == Result.STALE) {
      state.updateAndGet(old -> old == State.CLOSED ? old : State.EXPIRED);
      throw new IllegalStateException("Session expired");
    }

    return reply;
  }

  Reply observe(String path, long after, Duration timeout) throws InterruptedException {
    requireConnected();
    return exchange(new Command(Action.READ, id, 0, List.of(), path, after), timeout);
  }

  Reply mutate(List<Edit> edits) throws InterruptedException {
    return mutate(edits, deadline(TIMEOUT));
  }

  synchronized Reply mutate(List<Edit> edits, Deadline deadline) throws InterruptedException {
    requireConnected();
    var timeout = deadline.remaining();
    pending = Optional.of(new Command(Action.MUTATE, id, ++sequence, edits, "/", -1));
    return finish(timeout);
  }

  private Reply finish(Duration timeout) throws InterruptedException {
    try {
      var reply = exchange(pending.orElseThrow(), timeout);
      pending = Optional.empty();
      state.compareAndSet(State.SUSPENDED, State.CONNECTED);
      return reply;
    } catch (RuntimeException | InterruptedException failure) {
      state.compareAndSet(State.CONNECTED, State.SUSPENDED);
      throw failure;
    }
  }

  /// Recover the last mutation. An empty result means its comparison failed.
  public synchronized Optional<String> resume() throws InterruptedException {
    if (state.get() != State.SUSPENDED) {
      throw new IllegalStateException("No suspended request");
    }

    var reply = finish(TIMEOUT);
    return reply.result() == Result.OK ? Optional.of(reply.path()) : Optional.empty();
  }

  /// Advance the session generation during an idle period. Every mutation also renews it.
  public void renew() throws InterruptedException {
    mutate(List.of());
  }

  // A caller that never got a ticket cannot retry its release. Stop renewing the session
  // so even a lost close request leaves the sweep free to remove the ticket.
  void abandon(Throwable failure) {
    try {
      close();
    } catch (RuntimeException cleanup) {
      failure.addSuppressed(cleanup);
    }
  }

  /// End local use. If the service is unreachable its expiry sweep will remove temporary nodes.
  @Override
  public synchronized void close() {
    var previous = state.getAndSet(State.CLOSED);
    if (previous == State.CLOSED || previous == State.EXPIRED) {
      return;
    }

    try {
      Coordination.call(endpoint, new Command(Action.CLOSE, id, 0, List.of(), "/", -1), TIMEOUT);
    } catch (InterruptedException interrupted) {
      Thread.currentThread().interrupt();
    }
  }
}
