package org.quorumkit.machine;

import java.util.Objects;
import org.jspecify.annotations.NullMarked;

/// The new state and the answer to this command.
///
/// @param <S> state type
/// @param <R> result type
/// @param state state to pass to the next command
/// @param result answer for the caller who submitted this command
@NullMarked
public record Transition<S, R>(S state, R result) {
  /// Pair the next state with the caller's answer.
  ///
  /// @param state immutable state to publish
  /// @param result receipt for this step
  /// @throws NullPointerException if either value is null
  public Transition {
    Objects.requireNonNull(state);
    Objects.requireNonNull(result);
  }
}
