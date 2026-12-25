package org.quorumkit.paxos;

import static java.nio.charset.StandardCharsets.UTF_8;

import java.io.IOException;
import java.util.Optional;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.transport.Transport;

/// How many replies does the cashier need? With five peers, four promises let a leader choose each
/// order with two votes. Every set of four includes someone from any pair of voters.
///
/// @param group unique name for this fixed group and log
/// @param size number of peers, from 1 through 64
/// @param prepareCount promises needed to take over the log
/// @param acceptCount votes needed to choose a command in one slot
/// @param checkpointFormat name of the saved state format, empty for a full log
@NullMarked
public record Paxos(
    String group, int size, int prepareCount, int acceptCount, Optional<String> checkpointFormat) {
  /// Maximum encoded size of one order in bytes.
  public static final int MAX_COMMAND_BYTES = 1024;

  /// Maximum encoded size of the application state and all its receipts in bytes.
  public static final int MAX_STATE_BYTES = 8 * 1024 * 1024;

  // See the disk and packet sizes in quorumkit/paxos/driver.hpp.
  static final int MAX_IMAGE_BYTES = 62 + 255 + 65536 * (21 + MAX_COMMAND_BYTES);
  static final int MAX_GENERATION_BYTES =
      MAX_IMAGE_BYTES + 4 + 255 + 8 + 8 + 4 + MAX_STATE_BYTES + 4 + 8;

  int packetLimit() {
    if (checkpointFormat.isEmpty()) {
      return MAX_IMAGE_BYTES - 3;
    }

    // Allow both names, a checkpoint identity and the range of this page.
    return 59 + 255 + 4 + 255 + 28 + 16 + 256 * (21 + MAX_COMMAND_BYTES);
  }

  /// Start with a full log.
  ///
  /// @param group unique name for this fixed group and log
  /// @param size number of acceptors
  /// @param prepareCount promises needed to lead
  /// @param acceptCount votes needed to choose a command
  public Paxos(String group, int size, int prepareCount, int acceptCount) {
    this(group, size, prepareCount, acceptCount, Optional.empty());
  }

  /// Check the group name and cross-phase intersection rule from Flexible Paxos, section 3.
  ///
  /// @param group nonblank UTF-8 name for the group
  /// @param size number of acceptors
  /// @param prepareCount prepare quorum size
  /// @param acceptCount accept quorum size
  /// @param checkpointFormat name of the application state format, empty for a full log
  /// @throws IllegalArgumentException for an invalid name, size or quorum pair
  public Paxos {
    checkName(group);
    checkpointFormat.ifPresent(Paxos::checkName);

    if (size < 1
        || size > 64
        || prepareCount < 1
        || prepareCount > size
        || acceptCount < 1
        || acceptCount > size
        || prepareCount + acceptCount <= size) {
      throw new IllegalArgumentException("Choose intersecting quorums within 1 to 64 peers");
    }
  }

  private static void checkName(String name) {
    if (name.isBlank()
        || name.length() > 255
        || !UTF_8.newEncoder().canEncode(name)
        || name.getBytes(UTF_8).length > 255) {
      throw new IllegalArgumentException("Choose a UTF-8 name of up to 255 bytes");
    }
  }

  /// Use a majority in both phases.
  ///
  /// @param group unique name for this group and log
  /// @param size number of peers
  /// @return a fixed group with matching quorum sizes
  public static Paxos majority(String group, int size) {
    int count = size / 2 + 1;
    return new Paxos(group, size, count, count);
  }

  /// Choose checkpoint storage for a new group. Use the same name and [StateMachine#snapshotsWith]
  /// codec at every peer. Include all receipts needed to answer retries. This group has its own
  /// disk and packet formats. Keep existing full logs on their original format.
  ///
  /// @param format nonblank UTF-8 name for the state encoding, up to 255 bytes
  /// @return a group ready to use [Replica#saveCheckpoint]
  public Paxos withCheckpoints(String format) {
    return new Paxos(group, size, prepareCount, acceptCount, Optional.of(format));
  }

  /// Open a new peer on its own platform thread. The first caller starts a ballot. Keep the store
  /// and transport available until the client closes.
  ///
  /// @param <S> application state
  /// @param <C> command type
  /// @param <R> receipt type
  /// @param peer local peer number
  /// @param store empty disk to borrow
  /// @param machine deterministic rule shared by the group
  /// @param transport authenticated routes for this group
  /// @return a client ready to serve calls and packets
  /// @throws IOException if opening or saving the disk failed
  public <S, C, R> Client<S, C, R> createClient(
      int peer, Store store, StateMachine<S, C, R> machine, Transport transport)
      throws IOException {
    return Service.start(this, peer, machine, transport, rule -> create(peer, store, rule));
  }

  /// Restart a managed peer with its original disk. A takeover can recover a sale whose receipt was
  /// lost before the restart.
  ///
  /// @param <S> application state
  /// @param <C> command type
  /// @param <R> receipt type
  /// @param peer local peer number
  /// @param store original disk to borrow
  /// @param machine original application rule
  /// @param transport authenticated routes for this group
  /// @return a client ready to serve calls and packets
  /// @throws IOException if opening or reading the disk failed
  /// @throws IllegalStateException for a missing, damaged or foreign image
  public <S, C, R> Client<S, C, R> reopenClient(
      int peer, Store store, StateMachine<S, C, R> machine, Transport transport)
      throws IOException {
    return Service.start(this, peer, machine, transport, rule -> reopen(peer, store, rule));
  }

  /// Create a new peer on the calling platform thread. Save the group and peer identity in an empty
  /// store before serving a request. Restart with [#reopen].
  ///
  /// @param <S> application state
  /// @param <C> command type
  /// @param <R> receipt type
  /// @param peer peer number from zero through `size - 1`
  /// @param store empty store for this peer
  /// @param machine application rule shared by all peers
  /// @return a new follower owned by this thread
  /// @throws IOException if the disk cannot be locked, read or written
  /// @throws IllegalArgumentException if the peer is outside the group
  /// @throws IllegalStateException if the store is in use or already has an image
  public <S, C, R> Replica<S, C, R> create(int peer, Store store, StateMachine<S, C, R> machine)
      throws IOException {
    return new Replica<>(this, peer, store, machine, /* create= */ true);
  }

  /// Recover a peer on the calling platform thread. Use the original store and application rule. A
  /// restarted peer learns the log from decisions or a fresh prepare.
  ///
  /// @param <S> application state
  /// @param <C> command type
  /// @param <R> receipt type
  /// @param peer peer number from zero through `size - 1`
  /// @param store the peer's promise and votes
  /// @param machine application rule to run in slot order
  /// @return a follower owned by this thread
  /// @throws IOException if the disk cannot be locked or read
  /// @throws IllegalArgumentException if the peer is outside the group
  /// @throws IllegalStateException if the store is in use or its image is missing, damaged or
  ///   belongs to another peer or group
  public <S, C, R> Replica<S, C, R> reopen(int peer, Store store, StateMachine<S, C, R> machine)
      throws IOException {
    return new Replica<>(this, peer, store, machine, /* create= */ false);
  }
}
