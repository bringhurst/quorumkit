package org.quorumkit.bpcon;

import org.jspecify.annotations.NullMarked;

/// One untrusted vote (2b). Pass matching votes in voter order to [Certificate#pack].
@NullMarked
public final class Vote {
  // Fixed fields, group name, roster fingerprints, command and voter number.
  static final int MAX_TEXT_BYTES = 51 + 255 + 64 * 64 + 1024 + 1;

  private final byte[] bytes;

  /// Copy a vote for delivery to a learner.
  ///
  /// @param bytes vote text with the voter number, followed by both signatures in [Identity#sign]
  ///   order
  public Vote(byte[] bytes) {
    if (bytes.length <= Identity.SIGNATURE_BYTES
        || bytes.length > MAX_TEXT_BYTES + Identity.SIGNATURE_BYTES) {
      throw new IllegalArgumentException("Invalid BPCon vote size");
    }
    this.bytes = bytes.clone();
  }

  /// {@return a copy of the vote and both signatures}
  public byte[] bytes() {
    return bytes.clone();
  }
}
