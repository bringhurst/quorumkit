package org.quorumkit.paxos.fast;

import static java.nio.charset.StandardCharsets.UTF_8;

import java.io.IOException;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.paxos.Store;

/// A fixed group for one drawing. Each prepare must meet every classic quorum and the overlap of
/// any two fast quorums. See *Fast Flexible Paxos*, equations 11 through 14.
///
/// @param group unique UTF-8 name for this drawing and voting policy
/// @param size number of voters, from 1 through 64
/// @param prepareCount promises needed in either kind of round
/// @param classicCount matching votes needed in a classic round
/// @param fastCount matching votes needed in a fast round
@NullMarked
public record FastPaxos(String group, int size, int prepareCount, int classicCount, int fastCount) {
  /// Check the group name and both intersection rules before opening a peer.
  ///
  /// @param group nonblank name of up to 255 bytes
  /// @param size number of voters
  /// @param prepareCount promises per prepare
  /// @param classicCount votes per classic decision
  /// @param fastCount votes per fast decision
  public FastPaxos {
    if (group.isBlank()
        || group.length() > 255
        || !UTF_8.newEncoder().canEncode(group)
        || group.getBytes(UTF_8).length > 255) {
      throw new IllegalArgumentException("Invalid Fast Paxos drawing name");
    }

    if (size < 1
        || size > 64
        || prepareCount < 1
        || prepareCount > size
        || classicCount < 1
        || classicCount > size
        || fastCount < 1
        || fastCount > size
        || prepareCount + classicCount <= size
        || prepareCount + 2 * fastCount <= 2 * size) {
      throw new IllegalArgumentException("Invalid Fast Paxos quorums");
    }
  }

  byte[] counts() {
    return new byte[] {(byte) size, (byte) prepareCount, (byte) classicCount, (byte) fastCount};
  }

  /// Start one voter with an empty store. Keep one writer on each disk.
  ///
  /// @param <S> application state
  /// @param <C> command type
  /// @param <R> receipt type
  /// @param peer number from zero through size minus one
  /// @param store disk to borrow until close
  /// @param machine deterministic rule for the drawing
  /// @return a replica owned by this platform thread
  /// @throws IOException if opening or saving the disk failed
  public <S, C, R> Replica<S, C, R> create(int peer, Store store, StateMachine<S, C, R> machine)
      throws IOException {
    return new Replica<>(this, peer, store, machine, /* create= */ true);
  }

  /// Restore the last promise and vote. The learner starts empty. An applicant can retry a proposal
  /// once the invitation arrives again. Use [Replica#recover] if that invitation was lost.
  ///
  /// @param <S> application state
  /// @param <C> command type
  /// @param <R> receipt type
  /// @param peer original peer number
  /// @param store latest complete disk for this voter
  /// @param machine same rule and encoding as before the crash
  /// @return a replica owned by this platform thread
  /// @throws IOException if opening the disk failed
  public <S, C, R> Replica<S, C, R> reopen(int peer, Store store, StateMachine<S, C, R> machine)
      throws IOException {
    return new Replica<>(this, peer, store, machine, /* create= */ false);
  }
}
