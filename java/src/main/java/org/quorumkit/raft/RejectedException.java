package org.quorumkit.raft;

import org.jspecify.annotations.NullMarked;

/// The replica declined the request before admission. The caller can try again.
@NullMarked
public class RejectedException extends IllegalStateException {
  private static final long serialVersionUID = 1L;

  RejectedException(String message) {
    super(message);
  }
}
