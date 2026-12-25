package org.quorumkit.raft;

import org.jspecify.annotations.NullMarked;

/// The replica declined the request. A rejected write never entered the log. The caller can try
/// again, possibly on a new leader. See [OutcomeUnknownException] for a lost reply.
@NullMarked
public class RejectedException extends IllegalStateException {
  private static final long serialVersionUID = 1L;

  RejectedException(String message) {
    super(message);
  }
}
