package org.quorumkit;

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

/// Start with one voter. Each addition returns the sum at its own log entry.
///
/// ```
/// var sums = StateMachine.of(0L, Codec.int64(), Long::sum);
/// try (var replica = Raft.inMemory("sums").open(sums)) {
///   long three = replica.submit(3L);
///   long five = replica.submit(2L);
/// }
/// ```
///
/// Give each durable voter its own directory. Use the same group name and initial voters on all
/// peers. Keep the description for recovery. Configuration methods return a new description.
///
/// ```
/// var local = Raft.group("sums").localPeer("a").directory(data).transport(network);
/// try (var replica = local.bootstrap("a", "b", "c").open(sums)) {
///   serve(replica);
/// }
///
/// // After a restart, recover the membership from disk.
/// try (var replica = local.open(sums)) {
///   serve(replica);
/// }
/// ```
@NullMarked
public final class Raft {
  private static final Duration DEFAULT_TIMEOUT = Duration.ofSeconds(5);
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

  /// Start a disposable voter and wait for its first election.
  public static Raft inMemory(String group) {
    return new Raft(
        id(group),
        "local",
        Optional.of(List.of("local")),
        "",
        Optional.empty(),
        DEFAULT_TIMEOUT,
        /* memory= */ true);
  }

  /// Name one history. Use a fresh name when replacing a whole group.
  public static Raft group(String group) {
    return new Raft(
        id(group),
        "",
        Optional.empty(),
        "",
        Optional.empty(),
        DEFAULT_TIMEOUT,
        /* memory= */ false);
  }

  public Raft localPeer(String peer) {
    durable();
    return new Raft(group, id(peer), initial, directory, transport, timeout, /* memory= */ false);
  }

  public Raft directory(Path directory) {
    durable();
    return new Raft(
        group,
        peer,
        initial,
        directory.toAbsolutePath().toString(),
        transport,
        timeout,
        /* memory= */ false);
  }

  public Raft transport(Transport transport) {
    durable();
    return new Raft(
        group, peer, initial, directory, Optional.of(transport), timeout, /* memory= */ false);
  }

  /// Set one deadline for queueing, replication and local application.
  public Raft requestTimeout(Duration timeout) {
    millis(timeout);
    return new Raft(group, peer, initial, directory, transport, timeout, memory);
  }

  /// Create a new store. A second bootstrap of the same store fails.
  public Raft bootstrap(String... peers) {
    durable();
    return new Raft(
        group,
        peer,
        Optional.of(voters(peers)),
        directory,
        transport,
        timeout,
        /* memory= */ false);
  }

  /// Open an empty learner. Ask the leader to add this peer once it can receive traffic.
  public Raft join() {
    durable();
    return new Raft(
        group, peer, Optional.of(List.of()), directory, transport, timeout, /* memory= */ false);
  }

  /// Recover local state. A durable voter can open while the rest of its group is offline.
  public <S, C, R> Replica<S, C, R> open(StateMachine<S, C, R> machine)
      throws InterruptedException {
    Objects.requireNonNull(machine);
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
          loop.start(
              () ->
                  Engine.open(
                      this,
                      machine,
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
    if (list.isEmpty() || list.size() > 512 || Set.copyOf(list).size() != list.size()) {
      throw new IllegalArgumentException("Choose 1 to 512 distinct voters");
    }

    list.forEach(Raft::id);
    return list;
  }

  static long millis(Duration timeout) {
    long value = timeout.toMillis();
    if (value <= 0) {
      throw new IllegalArgumentException("Timeout must be at least one millisecond");
    }

    return value;
  }
}
