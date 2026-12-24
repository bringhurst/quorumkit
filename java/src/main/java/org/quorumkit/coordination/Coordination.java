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
import org.quorumkit.Replica;
import org.quorumkit.Simulation;
import org.quorumkit.coordination.Tree.Action;
import org.quorumkit.coordination.Tree.Command;
import org.quorumkit.coordination.Tree.Reply;

/// Open a session on a replicated tree. A client only needs an endpoint. The service runs
/// on ordinary replicas and looks up the current leader for each request.
///
/// ```
/// var service = Coordination.serve(cluster, Duration.ofSeconds(30));
/// try (var shop = Coordination.connect(service)) {
///   var name = shop.node("/name", Codec.utf8());
///   name.create("Moon");
///   var first = name.read();
///   name.compareAndSet(first.version(), "Steve");
/// }
/// ```
///
/// Run [Service#sweep] regularly and renew idle sessions before their timeout. Use an
/// authenticated endpoint between trusted participants. The host must restrict each client to its
/// own session. Session numbers are public identifiers.
@NullMarked
public final class Coordination {
  private Coordination() {}

  /// Carry one JSON request and reply. Forward interruption and the remaining deadline.
  @FunctionalInterface
  public interface Endpoint {
    String exchange(String request, Duration timeout) throws InterruptedException;
  }

  public static Session connect(Endpoint endpoint) throws InterruptedException {
    return connect(
        endpoint, endpoint instanceof Service service ? service.clock : Deadline::systemMillis);
  }

  /// Pass `cluster::nowMillis` when a test wraps the service to delay or drop replies.
  public static Session connect(Endpoint endpoint, LongSupplier nowMillis)
      throws InterruptedException {
    var open = new Command(Action.OPEN, 0, 0, List.of(), "/", -1);
    return new Session(endpoint, call(endpoint, open, Session.TIMEOUT).revision(), nowMillis);
  }

  static Reply call(Endpoint endpoint, Command command, Duration timeout)
      throws InterruptedException {
    String response = endpoint.exchange(Tree.JSON.writeValueAsString(command), timeout);
    return Tree.JSON.readValue(response, Reply.class);
  }

  /// Look up the current leader without blocking. A request can fail during an election.
  public static Service serve(
      Supplier<Replica<Tree, Command, Reply>> leader, Duration idleTimeout) {
    return new Service(ignored -> leader.get(), idleTimeout, Deadline::systemMillis);
  }

  /// Drive the service and its local sessions with the same virtual clock as the voters.
  public static Service serve(Simulation<Tree, Command, Reply> cluster, Duration idleTimeout) {
    return new Service(cluster::awaitLeader, idleTimeout, cluster::nowMillis);
  }

  /// Only the leader schedules expiry. After a change of term give every session a full renewal
  /// interval. An expiry proposal carries the observed sequence. A later renewal defeats it even
  /// when the proposal spends time in the log.
  public static final class Service implements Endpoint {
    private record Sample(long sequence, long since) {}

    private final Map<Long, Sample> observed = new HashMap<>();
    private final Function<Duration, Replica<Tree, Command, Reply>> leader;
    private final LongSupplier clock;
    private final long timeoutMillis;
    private long term;
    private long lastSweep;

    private Service(
        Function<Duration, Replica<Tree, Command, Reply>> leader,
        Duration timeout,
        LongSupplier clock) {
      this.leader = leader;
      this.clock = clock;
      timeoutMillis = timeout.toMillis();
      if (timeoutMillis < 1) {
        throw new IllegalArgumentException("Choose a positive session timeout");
      }
    }

    @Override
    public String exchange(String request, Duration timeout) throws InterruptedException {
      var deadline = Deadline.after(clock, timeout);
      var command = Tree.JSON.readValue(request, Command.class);
      if (command.action() == Action.EXPIRE) {
        throw new IllegalArgumentException("Only the service can expire a session");
      }

      var replica = leader.apply(deadline.remaining());
      var owner = replica.requireLeadership();

      @Var Reply reply;
      if (command.action() == Action.READ) {
        long before = replica.status().applied();
        reply = owner.read(deadline.remaining()).observe(command);

        if (reply.result() == Tree.Result.OK && reply.revision() == command.after()) {
          replica.awaitAppliedAfter(before, deadline.remaining());
          reply = owner.read(deadline.remaining()).observe(command);
        }
      } else {
        reply = owner.submit(command, deadline.remaining());
      }

      return Tree.JSON.writeValueAsString(reply);
    }

    /// Pass elapsed milliseconds from one monotonic clock. Simulations can pass virtual time.
    public synchronized void sweep(long now) throws InterruptedException {
      if (now < lastSweep) {
        throw new IllegalArgumentException("Clock moved backwards");
      }
      lastSweep = now;

      var owner = leader.apply(Session.TIMEOUT).requireLeadership();
      var sessions = owner.read().image.sessions();
      if (owner.term() != term) {
        term = owner.term();
        observed.clear();
      }

      observed.keySet().retainAll(sessions.keySet());
      for (long id : sessions.keySet().stream().sorted().toList()) {
        long sequence = sessions.get(id).sequence();
        var previous = observed.get(id);
        if (previous == null || previous.sequence() != sequence) {
          observed.put(id, new Sample(sequence, now));
        } else if (now - previous.since() >= timeoutMillis) {
          owner.submit(new Command(Action.EXPIRE, id, sequence, List.of(), "/", -1));
          observed.remove(id);
        }
      }
    }
  }
}
