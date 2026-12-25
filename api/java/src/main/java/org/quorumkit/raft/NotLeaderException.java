package org.quorumkit.raft;

import org.jspecify.annotations.NullMarked;

/// This peer cannot lead the requested term. Look up the leader again.
@NullMarked
public final class NotLeaderException extends RejectedException {
  private static final long serialVersionUID = 1L;

  NotLeaderException() {
    super("No ready leader here for this term");
  }
}
