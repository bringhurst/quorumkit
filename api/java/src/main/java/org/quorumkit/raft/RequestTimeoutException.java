package org.quorumkit.raft;

import org.jspecify.annotations.NullMarked;

/// The deadline passed before a read, wait or unstarted request could finish.
@NullMarked
public final class RequestTimeoutException extends IllegalStateException {
  private static final long serialVersionUID = 1L;

  RequestTimeoutException(Throwable cause) {
    super("Request timed out", cause);
  }

  /// Report a deadline that expired without an earlier failure.
  public RequestTimeoutException() {
    super("Request timed out");
  }
}
