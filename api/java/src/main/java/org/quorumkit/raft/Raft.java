package org.quorumkit.raft;

import com.google.errorprone.annotations.CanIgnoreReturnValue;
import java.nio.charset.StandardCharsets;
import java.nio.file.Path;
import java.time.Duration;
import java.util.List;
import java.util.Objects;
import java.util.Optional;
import java.util.Set;
import java.util.concurrent.ThreadLocalRandom;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.machine.StateMachine;

/// Start with one voter. Each addition returns the sum at its own log entry.
///
/// ```
/// var orderTotal = StateMachine.returningNewState(0L, Codec.int64(), Long::sum);
///
/// try (var replica = Raft.inMemory("orders").open(orderTotal)) {
///   // Each submission returns the total after that batch of orders.
///   long morningTotal = replica.submit(3L); // 3
///   long dailyTotal = replica.submit(2L); // 5
/// }
/// ```
///
/// Give each durable voter its own directory. Use the same group name and initial voters on all
/// peers. Keep the description for recovery. Configuration methods return a new description.
///
/// ```
/// var peerConfig =
///     Raft.group("orders").localPeer("a").directory(dataDirectory).transport(peerTransport);
///
/// // Bootstrap only on the first start. The store remembers later membership changes.
/// try (var replica = peerConfig.bootstrap("a", "b", "c").open(orderTotal)) {
///   serveOrders(replica);
/// }
///
/// try (var recoveredReplica = peerConfig.open(orderTotal)) {
///   serveOrders(recoveredReplica);
/// }
/// ```
@NullMarked
public final class Raft {
  private static final Duration DEFAULT_REQUEST_TIMEOUT = Duration.ofSeconds(5);
  final String group;
  final String peer;
  final Optional<List<String>> initial;
  final String directory;
  final Optional<Transport> transport;
  final Duration timeout;
  private final boolean memory;

  private Raft(
      String group,
      String peer,
      Optional<List<String>> initial,
      String directory,
      Optional<Transport> transport,
      Duration timeout,
      boolean memory) {
    this.group = group;
    this.peer = peer;
    this.initial = initial;
    this.directory = directory;
    this.transport = transport;
    this.timeout = timeout;
    this.memory = memory;
  }

  /// Configure a disposable voter. Opening it waits for its first election.
  ///
  /// @param groupId name of the disposable group
  /// @return a configuration with one voter named `local` and an empty in-memory log
  /// @throws IllegalArgumentException if the group name is invalid
  public static Raft inMemory(String groupId) {
    return new Raft(
        id(groupId),
        "local",
        Optional.of(List.of("local")),
        "",
        Optional.empty(),
        DEFAULT_REQUEST_TIMEOUT,
        /* memory= */ true);
  }

  /// Name one history. Use a fresh name when replacing a whole group.
  ///
  /// A group or peer ID must be nonblank, encodable as UTF-8 and at most 256 Java characters long.
  /// It cannot contain a zero character.
  ///
  /// @param groupId name shared by all peers in the group
  /// @return a durable configuration ready for [#localPeer] and [#directory]
  /// @throws IllegalArgumentException if the group name is invalid
  public static Raft group(String groupId) {
    return new Raft(
        id(groupId),
        "",
        Optional.empty(),
        "",
        Optional.empty(),
        DEFAULT_REQUEST_TIMEOUT,
        /* memory= */ false);
  }

  /// Choose the ID other peers use to reach this replica.
  ///
  /// @param peerId stable name for this store, following the rules in [#group]
  /// @return a configuration for that peer
  /// @throws IllegalArgumentException if the peer ID is invalid
  /// @throws IllegalStateException for an in-memory replica
  public Raft localPeer(String peerId) {
    durable();
    return new Raft(group, id(peerId), initial, directory, transport, timeout, /* memory= */ false);
  }

  /// Give one replica its own directory for the log, term, vote and snapshots.
  ///
  /// @param dataDirectory path to open on this host, resolved to an absolute path now
  /// @return a configuration that uses this store on [#open]
  /// @throws IllegalStateException for an in-memory replica
  public Raft directory(Path dataDirectory) {
    durable();
    return new Raft(
        group,
        peer,
        initial,
        dataDirectory.toAbsolutePath().toString(),
        transport,
        timeout,
        /* memory= */ false);
  }

  /// Route messages between peers in this group.
  ///
  /// @param peerTransport application transport that authenticates each sender
  /// @return a configuration that binds the local route on [#open]
  /// @throws IllegalStateException for an in-memory replica
  public Raft transport(Transport peerTransport) {
    durable();
    return new Raft(
        group, peer, initial, directory, Optional.of(peerTransport), timeout, /* memory= */ false);
  }

  /// Set one deadline for queueing, replication and local application.
  ///
  /// @param timeout default for calls without a timeout, in whole milliseconds
  /// @return a configuration with this deadline in place of the five-second default
  /// @throws IllegalArgumentException if the duration is shorter than a millisecond
  public Raft requestTimeout(Duration timeout) {
    millis(timeout);
    return new Raft(group, peer, initial, directory, transport, timeout, memory);
  }

  /// Choose the first voter list. Use the same list on every voter. [#open] creates the store and
  /// refuses to bootstrap an existing one.
  ///
  /// @param initialVoters one to 512 distinct peer IDs including the local peer
  /// @return a configuration for the first start of a voter
  /// @throws IllegalArgumentException if the list is empty, too large or contains duplicate or
  ///   invalid IDs
  /// @throws IllegalStateException for an in-memory replica
  public Raft bootstrap(String... initialVoters) {
    durable();
    return new Raft(
        group,
        peer,
        Optional.of(voters(initialVoters)),
        directory,
        transport,
        timeout,
        /* memory= */ false);
  }

  /// Configure an empty learner. Once it can receive traffic, call [Leadership#addVoter].
  ///
  /// @return a configuration for the first start of a peer without voting rights
  /// @throws IllegalStateException for an in-memory replica
  public Raft joinAsLearner() {
    durable();
    return new Raft(
        group, peer, Optional.of(List.of()), directory, transport, timeout, /* memory= */ false);
  }

  /// Start the configured replica. Without [#bootstrap] or [#joinAsLearner], reopen its store. A
  /// durable voter can open while the rest of its group is offline.
  ///
  /// @param <S> state visible to readers
  /// @param <C> command written to the log
  /// @param <R> result of applying one command
  /// @param stateMachine application to restore and run on the peer's event thread
  /// @return an open peer owned by the caller. Close it to release its route and store.
  /// @throws IllegalStateException if required settings are missing or the store cannot open
  /// @throws IllegalArgumentException if the initial voters omit the local peer
  /// @throws RequestTimeoutException if the in-memory voter misses its election deadline
  /// @throws InterruptedException if interrupted while waiting for the in-memory election
  public <S, C, R> Replica<S, C, R> open(StateMachine<S, C, R> stateMachine)
      throws InterruptedException {
    Objects.requireNonNull(stateMachine);
    if (!memory && (peer.isEmpty() || directory.isEmpty())) {
      throw new IllegalStateException("Choose a local peer and directory");
    }

    if (initial.isPresent() && !initial.get().isEmpty() && !initial.get().contains(peer)) {
      throw new IllegalArgumentException("Initial voters must include the local peer");
    }

    if (!memory && transport.isEmpty() && initial.map(list -> list.size() != 1).orElse(false)) {
      throw new IllegalStateException("Configure a peer transport");
    }

    var loop = new EventLoop.Live(peer);
    try {
      var replica =
          loop.start(() ->
              Engine.open(
                  this,
                  stateMachine,
                  loop,
                  ThreadLocalRandom.current().nextLong(),
                  Optional.empty()));
      if (memory) {
        try {
          replica.awaitLeadership(timeout);
        } catch (InterruptedException | RuntimeException failure) {
          replica.close();
          throw failure;
        }
      }

      return replica;
    } catch (RuntimeException | Error failure) {
      loop.shutdown();
      throw failure;
    }
  }

  private void durable() {
    if (memory) {
      throw new IllegalStateException("Use Raft.group to configure a durable peer");
    }
  }

  @CanIgnoreReturnValue
  static String id(String value) {
    if (value.isBlank()
        || value.length() > 256
        || value.indexOf('\0') >= 0
        || !StandardCharsets.UTF_8.newEncoder().canEncode(value)) {
      throw new IllegalArgumentException("Invalid group or peer name");
    }

    return value;
  }

  static List<String> voters(String[] peers) {
    var list = List.of(peers);
    checkVoters(list);
    return list;
  }

  static void checkVoters(List<String> list) {
    if (list.isEmpty() || list.size() > 512 || Set.copyOf(list).size() != list.size()) {
      throw new IllegalArgumentException("Choose 1 to 512 distinct voters");
    }

    list.forEach(Raft::id);
  }

  static long millis(Duration timeout) {
    long value = timeout.toMillis();
    if (value <= 0) {
      throw new IllegalArgumentException("Timeout must be at least one millisecond");
    }

    return value;
  }
}
