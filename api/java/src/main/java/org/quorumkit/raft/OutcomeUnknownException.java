package org.quorumkit.raft;

import org.jspecify.annotations.NullMarked;

/// A write may have committed. Check the replicated result before retrying. For example, include an
/// order number in each command and store the receipt under that number in the state machine.
@NullMarked
public final class OutcomeUnknownException extends IllegalStateException {
  private static final long serialVersionUID = 1L;

  OutcomeUnknownException(Throwable cause) {
    super("The write may have committed", cause);
  }
}
