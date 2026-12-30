package org.quorumkit.raft;

import org.jspecify.annotations.NullMarked;

/// The caller was interrupted after the peer admitted a command or membership change. The write can
/// still commit. Check for a saved result or read the group's membership before trying again.
@NullMarked
public final class InterruptedWriteException extends InterruptedException {
  private static final long serialVersionUID = 1L;

  InterruptedWriteException(InterruptedException cause) {
    super("Interrupted with a Raft write in progress");
    initCause(cause);
  }
}
