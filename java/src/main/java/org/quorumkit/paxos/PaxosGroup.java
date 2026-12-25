package org.quorumkit.paxos;

import java.io.IOException;
import java.util.Optional;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.transport.Transport;

/// Can two cashiers settle an order? [Paxos] counts the replies. [VotingSets] checks who answered.
/// Both policies run the same log. Give every voter the same fixed policy and group name.
@NullMarked
public sealed interface PaxosGroup permits Paxos, VotingSets {
  /// {@return the unique name for this fixed group and log}
  String group();

  /// {@return the number of peers, from 1 through 64}
  int size();

  /// {@return the name of the saved state format, empty for a full log}
  Optional<String> checkpointFormat();

  /// {@return the maximum packet size in bytes, including the voting policy}
  default int packetLimit() {
    int extra = Header.overhead(this);
    if (checkpointFormat().isEmpty()) {
      return Paxos.MAX_IMAGE_BYTES - 3 + extra;
    }

    // Allow both names, a checkpoint identity and the range of this page.
    return 59 + 255 + 4 + 255 + 28 + 16 + 256 * (21 + Paxos.MAX_COMMAND_BYTES) + extra;
  }

  /// Choose checkpoint storage for a new group. Use the same name and [StateMachine#snapshotsWith]
  /// codec at every peer. Include all receipts needed to answer retries. This group has its own
  /// disk and packet formats. Keep existing full logs on their original format.
  ///
  /// @param format nonblank UTF-8 name for the state encoding, up to 255 bytes
  /// @return a group ready to use [Replica#saveCheckpoint]
  PaxosGroup withCheckpoints(String format);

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
  default <S, C, R> Client<S, C, R> createClient(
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
  default <S, C, R> Client<S, C, R> reopenClient(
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
  default <S, C, R> Replica<S, C, R> create(int peer, Store store, StateMachine<S, C, R> machine)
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
  default <S, C, R> Replica<S, C, R> reopen(int peer, Store store, StateMachine<S, C, R> machine)
      throws IOException {
    return new Replica<>(this, peer, store, machine, /* create= */ false);
  }
}
