package org.quorumkit.raft;

import com.google.errorprone.annotations.InlineMe;
import java.time.Duration;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Optional;
import java.util.Set;
import java.util.SplittableRandom;
import java.util.TreeMap;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.CompletionStage;
import org.jspecify.annotations.NullMarked;

/// Replay a failure with the same machine, driver, peer names and seed. Each blocking call advances
/// the virtual clock through the next timer or packet delivery until the call finishes.
///
/// ```
/// var orderTotal = StateMachine.returningNewState(0L, Codec.int64(), Long::sum);
/// var crashTest = Simulation.group("orders").voters("a", "b", "c").seed(42);
///
/// try (var cluster = crashTest.open(orderTotal)) {
///   var originalLeader = cluster.awaitLeader();
///   var batchReceipt = originalLeader.submitWithPosition(3L);
///   cluster.crash(originalLeader);
///
///   // The new leader must know about the batch we acknowledged.
///   var newLeader = cluster.awaitLeader();
///   IO.println(newLeader.readWithQuorum()); // 3
///
///   // Restart from the same disk and wait for this peer to apply the batch.
///   var restartedPeer = cluster.restart(originalLeader.localPeer());
///   restartedPeer.readAtLeast(batchReceipt.position(), Duration.ofSeconds(2));
/// }
/// ```
///
/// Run the scenario on one platform thread. A simulated disk keeps completed synchronous writes
/// through a crash. The transport delays requests and replies independently. An isolated link drops
/// packets until [#healNetwork()].
@NullMarked
public final class Simulation<S, C, R> implements AutoCloseable {
  private final String group;
  private final StateMachine<S, C, R> machine;
  private final Timeline clock = new Timeline();
  private final Map<String, Replica<S, C, R>> running = new TreeMap<>();
  private final Map<String, NativeDriver> stores = new TreeMap<>();
  private final SplittableRandom random;
  private final List<String> trace = new ArrayList<>();
  private final Network network = new Network();
  private boolean closed;

  private Simulation(String group, long seed, StateMachine<S, C, R> machine) {
    this.group = group;
    this.machine = machine;
    random = new SplittableRandom(seed);
    trace.add("seed " + seed);
  }

  /// Choose the group name, initial voters and replay seed.
  public static Plan group(String groupId) {
    return new Plan(Raft.id(groupId), List.of(), 1);
  }

  /// A reusable schedule description. Each open starts with empty disks.
  public static final class Plan {
    private final String group;
    private final List<String> voters;
    private final long seed;

    private Plan(String group, List<String> voters, long seed) {
      this.group = group;
      this.voters = voters;
      this.seed = seed;
    }

    /// Bootstrap the group with these peer IDs in the given order.
    public Plan voters(String... initialVoters) {
      return new Plan(group, Raft.voters(initialVoters), seed);
    }

    /// Choose the random sequence for election timers and packet delays.
    public Plan seed(long replaySeed) {
      return new Plan(group, voters, replaySeed);
    }

    /// Start all voters with fresh stores and one virtual clock.
    public <S, C, R> Simulation<S, C, R> open(StateMachine<S, C, R> stateMachine) {
      if (voters.isEmpty()) {
        throw new IllegalStateException("Choose the initial voters");
      }

      var simulation = new Simulation<>(group, seed, stateMachine);
      try {
        for (var peer : voters) {
          simulation.start(peer, voters);
        }

        return simulation;
      } catch (RuntimeException | Error failure) {
        simulation.close();
        throw failure;
      }
    }
  }

  private Replica<S, C, R> start(String peer, List<String> voters) {
    if (closed || running.containsKey(peer)) {
      throw new IllegalStateException("Cannot start " + peer);
    }

    var local = Raft.group(group).localPeer(peer).transport(network);
    var config =
        voters.isEmpty() ? local.joinAsLearner() : local.bootstrap(voters.toArray(String[]::new));
    var replica =
        Engine.open(
            config, machine, clock, random.nextLong(), Optional.ofNullable(stores.get(peer)));
    stores.put(peer, replica.engine.driver);
    running.put(peer, replica);
    record("open " + peer);
    return replica;
  }

  /// Start an empty learner before asking the current leader to add it.
  public Replica<S, C, R> startLearner(String peerId) {
    if (stores.containsKey(peerId)) {
      throw new IllegalArgumentException("Peer already has a log");
    }

    return start(peerId, List.of());
  }

  /// @deprecated Use [#startLearner].
  @InlineMe(replacement = "this.startLearner(peerId)")
  @Deprecated
  public Replica<S, C, R> join(String peerId) {
    return startLearner(peerId);
  }

  /// Look up a running replica by its peer ID.
  public Replica<S, C, R> peer(String peerId) {
    var replica = running.get(peerId);
    if (replica == null) {
      throw new IllegalArgumentException("No running peer " + peerId);
    }

    return replica;
  }

  /// Find a ready leader on a connected link. A subsequent read must still confirm a quorum.
  public Replica<S, C, R> awaitLeader() {
    return awaitLeader(Duration.ofSeconds(10));
  }

  /// Stop waiting when the caller's remaining time runs out, even during an election.
  public Replica<S, C, R> awaitLeader(Duration timeout) {
    long deadline = Math.addExact(clock.now(), Raft.millis(timeout));
    clock.runUntil(deadline, () -> leader().isPresent());

    var result = leader().orElseThrow(RequestTimeoutException::new);
    record("leader " + result.localPeer() + " term " + result.status().term());
    return result;
  }

  private Optional<Replica<S, C, R>> leader() {
    return running.values().stream()
        .filter(peer -> !network.isolated.contains(peer.localPeer()))
        .filter(peer -> peer.status().leaderReady() && !peer.status().transferring())
        .findFirst();
  }

  /// Stop delivery and discard volatile state. Old replica and leadership handles stay closed.
  public void crash(Replica<S, C, R> replica) {
    clock.checkBlocking();
    if (!running.remove(replica.localPeer(), replica)) {
      throw new IllegalArgumentException("Replica is not running in this group");
    }

    replica.close();
    record("crash " + replica.localPeer());
  }

  /// Reopen a crashed peer on its original disk.
  public Replica<S, C, R> restart(String peerId) {
    if (!stores.containsKey(peerId)) {
      throw new IllegalArgumentException("No disk for " + peerId);
    }

    return start(peerId, List.of());
  }

  /// Drop packets to and from a peer while its clock keeps running.
  public void isolate(String peerId) {
    network.isolated.add(peer(peerId).localPeer());
    record("isolate " + peerId);
  }

  /// Reconnect all isolated peers. Crashed peers still need [#restart].
  public void healNetwork() {
    network.isolated.clear();
    record("heal");
  }

  /// Process every event through the target time, including new deliveries scheduled along the way.
  public void advanceTime(Duration elapsed) {
    clock.runUntil(Math.addExact(clock.now(), Raft.millis(elapsed)), () -> false);
  }

  /// @deprecated Use [#healNetwork()].
  @InlineMe(replacement = "this.healNetwork()")
  @Deprecated
  public void heal() {
    healNetwork();
  }

  /// @deprecated Use [#advanceTime].
  @InlineMe(replacement = "this.advanceTime(elapsed)")
  @Deprecated
  public void advance(Duration elapsed) {
    advanceTime(elapsed);
  }

  /// Read the same virtual clock used for elections and message delivery.
  public long nowMillis() {
    return clock.now();
  }

  /// Inspect the seed, virtual times and packet routes to compare two runs.
  public List<String> trace() {
    return List.copyOf(trace);
  }

  private void record(String event) {
    trace.add(clock.now() + " " + event);
  }

  /// Stop all peers and discard the simulated disks.
  @Override
  public void close() {
    clock.checkBlocking();
    if (closed) {
      return;
    }

    closed = true;
    running.values().forEach(Replica::close);
    running.clear();
    stores.values().forEach(NativeDriver::close);
    stores.clear();
    clock.shutdown();
  }

  private final class Network implements Transport {
    private final Map<String, Receiver> routes = new HashMap<>();
    private final Set<String> isolated = new HashSet<>();

    @Override
    public Registration bind(String group, String peer, Receiver receiver) {
      routes.put(peer, receiver);
      return () -> routes.remove(peer, receiver);
    }

    private void deliver(String from, String to, Runnable delivery) {
      if (isolated.contains(from) || isolated.contains(to)) {
        record("drop " + from + " " + to);
        return;
      }

      clock.schedule(
          clock.now() + random.nextInt(1, 15),
          () -> {
            if (!isolated.contains(from) && !isolated.contains(to)) {
              record("deliver " + from + " " + to);
              delivery.run();
            }
          });
    }

    @Override
    public CompletionStage<byte[]> send(String group, String from, String to, byte[] request) {
      var reply = new CompletableFuture<byte[]>();
      deliver(
          from,
          to,
          () -> {
            var receiver = routes.get(to);
            if (receiver != null) {
              receiver
                  .receive(from, request)
                  .whenComplete((value, failure) ->
                      deliver(
                          to,
                          from,
                          () -> {
                            if (failure == null) {
                              reply.complete(value);
                            } else {
                              reply.completeExceptionally(failure);
                            }
                          }));
            }
          });

      return reply;
    }
  }
}
