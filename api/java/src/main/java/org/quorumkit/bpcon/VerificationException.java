package org.quorumkit.bpcon;

import org.jspecify.annotations.NullMarked;

/// The verifier could not establish a decision. Several checks can fail on the same receipt.
@NullMarked
public final class VerificationException extends RuntimeException {
  private static final long serialVersionUID = 1L;

  /// Which check stopped the verifier?
  @NullMarked
  public enum Reason {
    /// The native verifier rejected the expected drawing.
    INVALID_DRAWING,
    /// The receipt has an invalid size or shape.
    MALFORMED,
    /// The statement cannot represent a vote in this drawing.
    WRONG_STATEMENT,
    /// The voter list is out of order, incomplete or includes an outsider.
    BAD_SIGNERS,
    /// A signature failed verification with its voter's key.
    BAD_SIGNATURE,
    /// The application codec could not read and reproduce the winning bytes.
    INVALID_VALUE,
    /// The verifier or its signature provider could not run.
    UNAVAILABLE
  }

  /// The failed check.
  private final Reason reason;

  VerificationException(Reason reason) {
    super(reason.name());
    this.reason = reason;
  }

  VerificationException(Reason reason, RuntimeException cause) {
    super(reason.name(), cause);
    this.reason = reason;
  }

  /// {@return the failed check}
  public Reason reason() {
    return reason;
  }
}
