package org.quorumkit.bpcon;

import org.jspecify.annotations.NullMarked;

/// A refused request leaves the vote and promise unchanged. No signature leaves the voter.
@NullMarked
public final class RefusalException extends RuntimeException {
  private static final long serialVersionUID = 1L;

  /// Which check stopped the request?
  public enum Reason {
    /// A signer, signature, count or vote body failed a check.
    INVALID_EVIDENCE,
    /// No applicant proposed this command for this drawing.
    NOT_PROPOSED,
    /// The ballot, saved records or permission rule ruled out this action.
    NOT_ALLOWED
  }

  /// The failed check.
  private final Reason reason;

  RefusalException(Reason reason) {
    super(reason.name());
    this.reason = reason;
  }

  /// {@return the failed check}
  public Reason reason() {
    return reason;
  }
}
