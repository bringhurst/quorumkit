package org.quorumkit.raft;

import java.util.Objects;
import org.jspecify.annotations.NullMarked;

/// The new state and the answer to this command.
@NullMarked
public record Transition<S, R>(S state, R result) {
  public Transition {
    Objects.requireNonNull(state);
    Objects.requireNonNull(result);
  }
}
