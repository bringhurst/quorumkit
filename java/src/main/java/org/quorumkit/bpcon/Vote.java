package org.quorumkit.bpcon;

import org.jspecify.annotations.NullMarked;

/// One untrusted vote (2b). Pass matching votes in voter order to [Certificate#pack].
@NullMarked
public final class Vote {
  private final byte[] bytes;

  /// Copy a vote for delivery to a learner.
  ///
  /// @param bytes vote text with the voter number, followed by the 64-byte signature
  public Vote(byte[] bytes) {
    if (bytes.length <= 64 || bytes.length > Certificate.MAX_BYTES) {
      throw new IllegalArgumentException("Invalid BPCon vote size");
    }
    this.bytes = bytes.clone();
  }

  /// {@return a copy of the vote and signature}
  public byte[] bytes() {
    return bytes.clone();
  }
}
