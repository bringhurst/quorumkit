package org.quorumkit.paxos.ring;

import static java.nio.charset.StandardCharsets.UTF_8;

import java.io.IOException;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.paxos.Store;

/// A fixed group deciding one command. A new path needs a fresh ballot. The group stays the same.
///
/// @param group unique UTF-8 name for this drawing and membership
/// @param size number of peers, from 1 through 64
@NullMarked
public record Unicast(String group, int size) {
  /// Check the name and size before opening any peers.
  ///
  /// @param group nonblank name of up to 255 bytes
  /// @param size number of voting and relay peers in the group
  public Unicast {
    if (group.isBlank()
        || group.length() > 255
        || !UTF_8.newEncoder().canEncode(group)
        || group.getBytes(UTF_8).length > 255
        || size < 1
        || size > 64) {
      throw new IllegalArgumentException("Invalid ring name or group size");
    }
  }

  /// Start a new peer. Give each peer its own empty store.
  ///
  /// @param <S> application state
  /// @param <C> command type
  /// @param <R> receipt type
  /// @param peer number from zero through size minus one
  /// @param store disk to borrow until close
  /// @param machine deterministic rule for the drawing
  /// @return a replica owned by this platform thread
  /// @throws IOException if the disk could not be opened or saved
  public <S, C, R> Replica<S, C, R> create(int peer, Store store, StateMachine<S, C, R> machine)
      throws IOException {
    return new Replica<>(this, peer, store, machine, /* create= */ true);
  }

  /// Restore the last promise, path and vote. Start the learner at the initial state. Keep any
  /// external effects safe to repeat after a crash.
  ///
  /// @param <S> application state
  /// @param <C> command type
  /// @param <R> receipt type
  /// @param peer original peer number
  /// @param store latest complete disk for this peer
  /// @param machine same rule and encoding as before the crash
  /// @return a replica owned by this platform thread
  /// @throws IOException if the disk could not be opened
  public <S, C, R> Replica<S, C, R> reopen(int peer, Store store, StateMachine<S, C, R> machine)
      throws IOException {
    return new Replica<>(this, peer, store, machine, /* create= */ false);
  }
}
