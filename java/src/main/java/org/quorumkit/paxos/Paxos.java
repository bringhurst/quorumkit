package org.quorumkit.paxos;

import static java.nio.charset.StandardCharsets.UTF_8;

import java.io.IOException;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.machine.StateMachine;

/// How many replies does the cashier need? With five peers, four promises let a leader choose each
/// order with two votes. Every set of four includes someone from any pair of voters.
///
/// @param group unique name for this fixed group and log
/// @param size number of peers, from 1 through 64
/// @param prepareCount promises needed to take over the log
/// @param acceptCount votes needed to choose a command in one slot
@NullMarked
public record Paxos(String group, int size, int prepareCount, int acceptCount) {
  /// Check the group name and cross-phase intersection rule from Flexible Paxos, section 3.
  ///
  /// @param group nonblank UTF-8 name for the group
  /// @param size number of acceptors
  /// @param prepareCount prepare quorum size
  /// @param acceptCount accept quorum size
  /// @throws IllegalArgumentException for an invalid name, size or quorum pair
  public Paxos {
    if (group.isBlank() || !UTF_8.newEncoder().canEncode(group)) {
      throw new IllegalArgumentException("Give the group a UTF-8 name");
    }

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

  /// Use a majority in both phases.
  ///
  /// @param group unique name for this group and log
  /// @param size number of peers
  /// @return a fixed group with matching quorum sizes
  public static Paxos majority(String group, int size) {
    int count = size / 2 + 1;
    return new Paxos(group, size, count, count);
  }

  /// Open a peer on the calling platform thread. Give each peer its own store and the same
  /// application rule. A restarted peer learns the log from decisions or a fresh prepare.
  ///
  /// @param <S> application state
  /// @param <C> command type
  /// @param <R> receipt type
  /// @param peer peer number from zero through `size - 1`
  /// @param store the peer's promise and votes
  /// @param machine application rule to run in slot order
  /// @return a follower owned by this thread
  /// @throws IOException if the disk cannot be read
  /// @throws IllegalArgumentException if the peer is outside the group
  /// @throws IllegalStateException if the image is invalid or belongs to another peer or group
  public <S, C, R> Replica<S, C, R> open(int peer, Store store, StateMachine<S, C, R> machine)
      throws IOException {
    if (peer < 0 || peer >= size) {
      throw new IllegalArgumentException("Peer outside the group");
    }

    return new Replica<>(this, peer, store, machine);
  }
}
