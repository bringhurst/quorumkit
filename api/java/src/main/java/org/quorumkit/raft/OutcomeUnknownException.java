package org.quorumkit.raft;

import org.jspecify.annotations.NullMarked;

/// A write may have committed. Check the replicated result before retrying. For example, have the
/// state machine save each receipt under the caller's ID and request number.
@NullMarked
public final class OutcomeUnknownException extends IllegalStateException {
  private static final long serialVersionUID = 1L;

  OutcomeUnknownException(Throwable cause) {
    super("The write may have committed", cause);
  }
}
