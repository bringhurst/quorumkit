package org.quorumkit.paxos;

import org.jspecify.annotations.NullMarked;

/// The caller left after admission. The command can still take effect.
@NullMarked
public final class InterruptedOrderException extends InterruptedException {
  private static final long serialVersionUID = 1L;

  InterruptedOrderException(InterruptedException cause) {
    super("Interrupted with a Paxos command in progress");
    initCause(cause);
  }
}
