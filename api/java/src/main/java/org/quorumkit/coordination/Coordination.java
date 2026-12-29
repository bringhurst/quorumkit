package org.quorumkit.coordination;

import com.google.errorprone.annotations.Var;
import java.time.Duration;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.function.Function;
import java.util.function.LongSupplier;
import java.util.function.Supplier;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.coordination.Tree.Action;
import org.quorumkit.coordination.Tree.Command;
import org.quorumkit.coordination.Tree.Reply;
import org.quorumkit.raft.Replica;
import org.quorumkit.raft.Simulation;

/// Open a session on a replicated tree. A client only needs an endpoint. The service runs on
/// ordinary replicas and looks up the current leader for each request.
///
/// ```
/// var sessionIdleTimeout = Duration.ofSeconds(30);
/// var service = Coordination.serve(cluster, sessionIdleTimeout);
///
/// try (var alice = Coordination.connect(service)) {
///   var name = alice.node("/name", Codec.utf8());
///   name.create("Dave");
///
///   // A second registrar may edit the file while Alice checks the spelling.
///   // The version catches even an edit that puts Dave back on the sign.
///   var before = name.read();
///   boolean corrected = name.compareAndSet(before.version(), "Steve");
/// }
/// ```
///
/// Run [Service#expireIdleSessions] regularly and renew idle sessions before their timeout. Use an
/// authenticated endpoint between trusted participants. The host must restrict each client to its
/// own session. Session numbers are public identifiers.
@NullMarked
public final class Coordination {
  private Coordination() {}

  /// Carry one JSON request and reply. Forward interruption and the remaining deadline.
  ///
  /// To trace a session, wrap the endpoint before calling [Coordination#connect(Endpoint)]. Start a
  /// span for each exchange on the calling thread. Keep the request and reply out of the span.
  @FunctionalInterface
  public interface Endpoint {
    /// Return one JSON reply or fail the request before its deadline.
    ///
    /// @param requestJson one request encoded by the session
    /// @param timeout time left for delivery, execution and the reply
    /// @return the JSON reply to this request
    /// @throws InterruptedException if the caller stops waiting. A mutation can still commit.
    String exchange(String requestJson, Duration timeout) throws InterruptedException;
  }

  /// Open a new session. A local simulation shares its virtual clock with the client.
  ///
  /// @param endpoint local service or an authenticated connection to it
  /// @return a connected session. Close it when its temporary nodes can go away.
  /// @throws InterruptedException if interrupted while opening the session
  public static Session connect(Endpoint endpoint) throws InterruptedException {
    return connect(
        endpoint, endpoint instanceof Service service ? service.clock : Deadline::systemMillis);
  }

  /// Pass `cluster::nowMillis` when a test wraps the service to delay or drop replies.
  ///
  /// @param endpoint route to the service
  /// @param nowMillis monotonic clock that measures the time spent in endpoint calls
  /// @return a connected session whose deadlines use that clock
  /// @throws InterruptedException if interrupted while opening the session
  public static Session connect(Endpoint endpoint, LongSupplier nowMillis)
      throws InterruptedException {
    var open = new Command(Action.OPEN, 0, 0, List.of(), "/", -1);
    return new Session(
        endpoint, call(endpoint, open, Session.DEFAULT_REQUEST_TIMEOUT).revision(), nowMillis);
  }

  static Reply call(Endpoint endpoint, Command command, Duration timeout)
      throws InterruptedException {
    String response = endpoint.exchange(Tree.JSON.writeValueAsString(command), timeout);
    return Tree.JSON.readValue(response, Reply.class);
  }

  /// Look up the current leader without blocking. A request can fail during an election.
  ///
  /// @param currentLeader lookup run at the start of each request. Return the local leader or fail
  ///   promptly.
  /// @param sessionIdleTimeout how long a session's sequence can stay unchanged before expiry
  /// @return a service whose host calls [Service#expireIdleSessions] regularly
  /// @throws IllegalArgumentException if the idle timeout is shorter than a millisecond
  public static Service serve(
      Supplier<Replica<Tree, Command, Reply>> currentLeader, Duration sessionIdleTimeout) {
    return new Service(ignored -> currentLeader.get(), sessionIdleTimeout, Deadline::systemMillis);
  }

  /// Drive the service and its local sessions with the same virtual clock as the voters.
  ///
  /// @param cluster simulated voters running [Tree#stateMachine()]
  /// @param sessionIdleTimeout virtual time a session can remain idle before expiry
  /// @return a service that spends the request deadline on leader lookup and execution
  /// @throws IllegalArgumentException if the idle timeout is shorter than a millisecond
  public static Service serve(
      Simulation<Tree, Command, Reply> cluster, Duration sessionIdleTimeout) {
    return new Service(cluster::awaitLeader, sessionIdleTimeout, cluster::nowMillis);
  }

  /// Only the leader schedules expiry. After a change of term give every session a full renewal
  /// interval. An expiry proposal carries the observed sequence. A later renewal defeats it even
  /// when the proposal spends time in the log.
  public static final class Service implements Endpoint {
    private record Sample(long sequence, long sinceMillis) {}

    private final Map<Long, Sample> observed = new HashMap<>();
    private final Function<Duration, Replica<Tree, Command, Reply>> leader;
    private final LongSupplier clock;
    private final long idleTimeoutMillis;
    private long term;
    private long lastSweepMillis;

    private Service(
        Function<Duration, Replica<Tree, Command, Reply>> leader,
        Duration timeout,
        LongSupplier clock) {
      this.leader = leader;
      this.clock = clock;
      idleTimeoutMillis = timeout.toMillis();
      if (idleTimeoutMillis < 1) {
        throw new IllegalArgumentException("Choose a positive session timeout");
      }
    }

    /// Route the call through one term. A watch that has seen the current revision waits for local
    /// progress and checks again with a quorum.
    ///
    /// @throws IllegalArgumentException if a client tries to expire a session
    @Override
    public String exchange(String requestJson, Duration timeout) throws InterruptedException {
      var deadline = Deadline.after(clock, timeout);
      var command = Tree.JSON.readValue(requestJson, Command.class);
      if (command.action() == Action.EXPIRE) {
        throw new IllegalArgumentException("Only the service can expire a session");
      }

      var replica = leader.apply(deadline.remaining());
      var owner = replica.requireLeadership();

      @Var Reply reply;
      if (command.action() == Action.READ) {
        long observedIndex = replica.status().appliedIndex();
        reply = owner.readWithQuorum(deadline.remaining()).observe(command);

        if (reply.result() == Tree.Result.OK && reply.revision() == command.after()) {
          replica.awaitAppliedAfter(observedIndex, deadline.remaining());
          reply = owner.readWithQuorum(deadline.remaining()).observe(command);
        }
      } else {
        reply = owner.submit(command, deadline.remaining());
      }

      return Tree.JSON.writeValueAsString(reply);
    }

    /// Propose expiry for sessions idle for a full interval. Call regularly with elapsed
    /// milliseconds from one monotonic clock. Simulations can pass [Simulation#nowMillis()].
    ///
    /// The first sample starts the interval. A change of term starts a fresh interval for every
    /// session.
    ///
    /// @param nowMillis elapsed milliseconds since a fixed starting point
    /// @throws IllegalArgumentException if the clock is negative or goes backwards
    /// @throws InterruptedException if interrupted while reading or expiring sessions
    public synchronized void expireIdleSessions(long nowMillis) throws InterruptedException {
      if (nowMillis < lastSweepMillis) {
        throw new IllegalArgumentException("Clock moved backwards");
      }

      lastSweepMillis = nowMillis;
      var owner = leader.apply(Session.DEFAULT_REQUEST_TIMEOUT).requireLeadership();
      var sessions = owner.readWithQuorum().image.sessions();

      if (owner.term() != term) {
        term = owner.term();
        observed.clear();
      }

      observed.keySet().retainAll(sessions.keySet());
      for (long id : sessions.keySet().stream().sorted().toList()) {
        long sequence = sessions.get(id).sequence();
        var previous = observed.get(id);
        if (previous == null || previous.sequence() != sequence) {
          observed.put(id, new Sample(sequence, nowMillis));
        } else if (nowMillis - previous.sinceMillis() >= idleTimeoutMillis) {
          owner.submit(new Command(Action.EXPIRE, id, sequence, List.of(), "/", -1));
          observed.remove(id);
        }
      }
    }
  }
}
