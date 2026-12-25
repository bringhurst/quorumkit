package org.quorumkit.bpcon;

import org.jspecify.annotations.NullMarked;

/// One untrusted promise report (1b). A report can carry a vote and up to 16 earlier approvals.
/// [Voter#approve] checks the ballot, drawing and both signatures.
@NullMarked
public final class Report {
  static final int MAX_TEXT_BYTES = 21982;

  private final byte[] bytes;

  /// Copy a report for delivery to another voter.
  ///
  /// @param bytes report text with the voter number, followed by both signatures in [Identity#sign]
  ///   order
  public Report(byte[] bytes) {
    if (bytes.length <= Identity.SIGNATURE_BYTES
        || bytes.length > MAX_TEXT_BYTES + Identity.SIGNATURE_BYTES) {
      throw new IllegalArgumentException("Invalid BPCon report size");
    }
    this.bytes = bytes.clone();
  }

  /// {@return a copy of the report and both signatures}
  public byte[] bytes() {
    return bytes.clone();
  }
}
