package org.quorumkit.paxos;

import org.jspecify.annotations.NullMarked;

/// This replica has closed. Recover the same peer from the latest complete image before handling
/// another call. The recovery may reveal a vote saved just before a failure.
@NullMarked
public final class StoppedException extends IllegalStateException {
  private static final long serialVersionUID = 1L;

  /// Report a call on a closed peer.
  public StoppedException() {
    super("Paxos replica closed");
  }
}
