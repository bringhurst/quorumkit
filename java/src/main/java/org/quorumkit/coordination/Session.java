package org.quorumkit.coordination;

import com.google.errorprone.annotations.InlineMe;
import java.time.Duration;
import java.util.List;
import java.util.Optional;
import java.util.concurrent.atomic.AtomicReference;
import java.util.function.LongSupplier;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.coordination.Tree.Action;
import org.quorumkit.coordination.Tree.Command;
import org.quorumkit.coordination.Tree.Edit;
import org.quorumkit.coordination.Tree.Reply;
import org.quorumkit.coordination.Tree.Result;
import org.quorumkit.raft.Codec;

/// One session owns its temporary nodes and serializes mutations. A lost reply suspends writes.
/// [#resume()] resends the same request number and recovers its receipt. A session can have at most
/// one such request. Close a session when its work ends so waiters can proceed immediately.
@NullMarked
public final class Session implements AutoCloseable {
  /// Only a suspended session can resume. Expiry and close end the session.
  public enum State {
    /// Ready for requests. The next call may discover expiry.
    CONNECTED,
    /// One mutation needs a reply. Call [Session#resume()].
    SUSPENDED,
    /// The service no longer recognizes this session.
    EXPIRED,
    /// The caller ended local use.
    CLOSED
  }

  static final Duration DEFAULT_REQUEST_TIMEOUT = Duration.ofSeconds(5);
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

  /// Return the client's last known state without contacting the service.
  public State state() {
    return state.get();
  }

  /// Describe a path. The first operation on the handle contacts the service.
  public <T> Node<T> node(String path, Codec<T> valueCodec) {
    return new Node<>(this, path, valueCodec);
  }

  /// Collect checks and edits to commit in one log entry.
  public Transaction transaction() {
    return new Transaction(this);
  }

  /// Choose the queue for a lock. [FencedLock#acquire] takes a ticket.
  public FencedLock fencedLock(String queuePath) {
    return new FencedLock(election(queuePath));
  }

  /// @deprecated Use [#fencedLock].
  @InlineMe(replacement = "this.fencedLock(queuePath)")
  @Deprecated
  public FencedLock lock(String queuePath) {
    return fencedLock(queuePath);
  }

  /// Elect an application worker from a queue of named candidates.
  public Election election(String queuePath) {
    return new Election(this, queuePath);
  }

  /// Share a signed 64-bit counter at this path.
  public Counter counter(String path) {
    return new Counter(node(path, Codec.int64()));
  }

  /// Reserve a directory for membership tickets with values of the same type.
  public <T> Members<T> members(String directoryPath, Codec<T> memberCodec) {
    return new Members<>(this, directoryPath, memberCodec);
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
    return mutate(edits, deadline(DEFAULT_REQUEST_TIMEOUT));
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

    var reply = finish(DEFAULT_REQUEST_TIMEOUT);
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
      Coordination.call(
          endpoint, new Command(Action.CLOSE, id, 0, List.of(), "/", -1), DEFAULT_REQUEST_TIMEOUT);
    } catch (InterruptedException interrupted) {
      Thread.currentThread().interrupt();
    }
  }
}
