package org.quorumkit.raft;

import com.google.errorprone.annotations.CanIgnoreReturnValue;
import java.nio.charset.StandardCharsets;
import java.nio.file.Path;
import java.time.Duration;
import java.util.List;
import java.util.Objects;
import java.util.Optional;
import java.util.Set;
import java.util.concurrent.CompletionException;
import java.util.concurrent.ThreadLocalRandom;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.internal.NativeHandle;
import org.quorumkit.machine.StateMachine;

/// Start with one voter. Each addition returns the sum at its own log entry.
///
/// ```
/// var feeTotal = StateMachine.returningNewState(0L, Codec.int64(), Long::sum);
///
/// try (var replica = Raft.inMemory("fees").open(feeTotal)) {
///   // Each submission returns the total after that payment.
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
///     Raft.group("fees").localPeer("a").directory(dataDirectory).transport(peerTransport);
///
/// // Bootstrap only on the first start. The store remembers later membership changes.
/// try (var replica = peerConfig.bootstrap("a", "b", "c").open(feeTotal)) {
///   collectFees(replica);
/// }
///
/// try (var recoveredReplica = peerConfig.open(feeTotal)) {
///   collectFees(recoveredReplica);
/// }
/// ```
@NullMarked
public final class Raft {
  private static final Duration DEFAULT_REQUEST_TIMEOUT = Duration.ofSeconds(5);
  private static final long DEFAULT_INSTALL_MS = 9000;
  final String group;
  final String peer;
  final Optional<List<String>> initial;
  final String directory;
  final Optional<Transport> transport;
  final Duration timeout;
  final long installMillis;
  final Optional<TransferPool> installs;
  private final boolean memory;

  private Raft(
      String group,
      String peer,
      Optional<List<String>> initial,
      String directory,
      Optional<Transport> transport,
      Duration timeout,
      long installMillis,
      Optional<TransferPool> installs,
      boolean memory) {
    this.group = group;
    this.peer = peer;
    this.initial = initial;
    this.directory = directory;
    this.transport = transport;
    this.timeout = timeout;
    this.installMillis = installMillis;
    this.installs = installs;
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
        DEFAULT_INSTALL_MS,
        Optional.empty(),
        /* memory= */ true);
  }

  /// Name one history. Use a fresh name when replacing a whole group.
  ///
  /// A group or peer ID must use 1 to 256 UTF-8 bytes and contain no NUL.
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
        DEFAULT_INSTALL_MS,
        Optional.empty(),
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
    return new Raft(
        group,
        id(peerId),
        initial,
        directory,
        transport,
        timeout,
        installMillis,
        installs,
        /* memory= */ false);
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
        installMillis,
        installs,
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
        group,
        peer,
        initial,
        directory,
        Optional.of(peerTransport),
        timeout,
        installMillis,
        installs,
        /* memory= */ false);
  }

  /// Set one deadline for queueing, replication and local application.
  ///
  /// @param timeout default for calls without a timeout, in whole milliseconds
  /// @return a configuration with this deadline in place of the five-second default
  /// @throws IllegalArgumentException if the duration is shorter than a millisecond
  public Raft requestTimeout(Duration timeout) {
    millis(timeout);
    return new Raft(
        group, peer, initial, directory, transport, timeout, installMillis, installs, memory);
  }

  /// Allow one outgoing snapshot exchange this long, including encoding and the receiver's install.
  /// Ordinary calls still have 300 ms. Set the transport timeout to cover the exchange. The learner
  /// has ten seconds in total to catch up, including any retries.
  ///
  /// @param timeout time for one install in whole milliseconds, from 1 to 9999
  /// @return a configuration with this budget in place of the nine-second default
  /// @throws IllegalArgumentException if the budget falls outside the learner's catch-up window
  public Raft snapshotTimeout(Duration timeout) {
    if (timeout.compareTo(Duration.ofSeconds(10)) >= 0) {
      throw new IllegalArgumentException("Allow less than ten seconds for a snapshot exchange");
    }
    return new Raft(
        group,
        peer,
        initial,
        directory,
        transport,
        this.timeout,
        millis(timeout),
        installs,
        memory);
  }

  /// Reserve a private stage before copying an incoming snapshot. The owner checks the pool before
  /// opening the store and binding the listener. Keep it open through [#open]. Use a separate pool
  /// for outgoing packets. Give the transport and application their own space.
  ///
  /// @param pool incoming snapshot allowance shared by voters in this process
  /// @return a configuration that requires a snapshot codec on open
  /// @throws IllegalStateException for an in-memory replica
  public Raft snapshotInstalls(TransferPool pool) {
    durable();
    return new Raft(
        group,
        peer,
        initial,
        directory,
        transport,
        timeout,
        installMillis,
        Optional.of(pool),
        /* memory= */ false);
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
        installMillis,
        installs,
        /* memory= */ false);
  }

  /// Configure an empty learner. Once it can receive traffic, call [Leadership#addVoter].
  ///
  /// @return a configuration for the first start of a peer without voting rights
  /// @throws IllegalStateException for an in-memory replica
  public Raft joinAsLearner() {
    durable();
    return new Raft(
        group,
        peer,
        Optional.of(List.of()),
        directory,
        transport,
        timeout,
        installMillis,
        installs,
        /* memory= */ false);
  }

  /// Permanently retire a closed voter after its removal. Use the same [#localPeer] and
  /// [#directory] as for a restart. Read membership on the leader after removal. Exclude other
  /// voter changes from that read through retirement. A disconnected voter can miss a later change.
  ///
  /// Keep the store for inspection and never reuse the peer name. A retry is safe.
  ///
  /// @param current a fresh, stable [Leadership#readMembership] result
  /// @throws IllegalStateException for a missing setting, an open store or a disk failure
  /// @throws IllegalArgumentException if the group names differ
  /// @throws StaleMembershipException if the view still needs this voter or trails its disk
  public void retire(Membership current) {
    durable();
    if (peer.isEmpty() || directory.isEmpty() || initial.isPresent()) {
      throw new IllegalStateException("Choose a local peer and directory as for a restart");
    }
    if (!group.equals(current.group())) {
      throw new IllegalArgumentException("Choose a membership read from this group");
    }
    if (!current.stable()) {
      throw new StaleMembershipException();
    }

    var request =
        new NativeDriver.Request()
            .text(directory)
            .text(peer)
            .text(group)
            .number(current.term())
            .number(current.appliedIndex())
            .number(current.configurationIndex())
            .peers(current.voters());
    if (!NativeHandle.raftRetire(request.toByteArray())) {
      throw new StaleMembershipException();
    }
  }

  /// Start the configured replica. Without [#bootstrap] or [#joinAsLearner], reopen its store. A
  /// durable voter can open while the rest of its group is offline.
  ///
  /// @param <S> state visible to readers
  /// @param <C> command written to the log
  /// @param <R> result of applying one command
  /// @param stateMachine application to restore and run on the peer's event thread
  /// @return an open peer owned by the caller. Close it to release its route and store.
  /// @throws IllegalStateException if required settings are missing
  /// @throws CompletionException if the replica thread fails to open the store or register its
  ///   route. Check the cause before retrying. A retired store cannot reopen.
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
    // Every UTF-16 code unit needs at least one byte. Check the length before
    // allocating and reject unpaired surrogates before getBytes replaces them.
    if (value.isEmpty()
        || value.length() > 256
        || value.indexOf('\0') >= 0
        || !StandardCharsets.UTF_8.newEncoder().canEncode(value)) {
      throw new IllegalArgumentException(
          "Use 1 to 256 UTF-8 bytes without NUL for a group or peer name");
    }

    int size = value.getBytes(StandardCharsets.UTF_8).length;
    if (size > 256) {
      throw new IllegalArgumentException("Group or peer name: " + size + " bytes, limit 256");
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
