package org.quorumkit.abd;

import org.jspecify.annotations.NullMarked;

/// The caller was interrupted after the peer admitted its write. The write can still take effect.
@NullMarked
public final class InterruptedWriteException extends InterruptedException {
  private static final long serialVersionUID = 1L;

  InterruptedWriteException(InterruptedException cause) {
    super("Interrupted with a register write in progress");
    initCause(cause);
  }
}
