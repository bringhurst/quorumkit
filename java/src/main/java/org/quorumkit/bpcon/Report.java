package org.quorumkit.bpcon;

import org.jspecify.annotations.NullMarked;

/// One untrusted promise report (1b). A report can carry a vote and up to 16 earlier approvals.
/// [Voter#approve] checks the ballot, drawing and signature.
@NullMarked
public final class Report {
  private final byte[] bytes;

  /// Copy a report for delivery to another voter.
  ///
  /// @param bytes report text with the voter number, followed by the 64-byte signature
  public Report(byte[] bytes) {
    if (bytes.length <= 64 || bytes.length > 19934 + 64) {
      throw new IllegalArgumentException("Invalid BPCon report size");
    }
    this.bytes = bytes.clone();
  }

  /// {@return a copy of the report and signature}
  public byte[] bytes() {
    return bytes.clone();
  }
}
