package org.quorumkit.paxos;

import org.jspecify.annotations.NullMarked;

/// This replica has closed. Reopen the same peer on its original disk before handling another call.
/// Recovery may reveal a vote saved just before a failure.
@NullMarked
public final class StoppedException extends IllegalStateException {
  private static final long serialVersionUID = 1L;

  /// Report a call on a closed peer.
  public StoppedException() {
    super("Paxos replica closed");
  }
}
