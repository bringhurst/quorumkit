package org.quorumkit.bpcon;

import org.jspecify.annotations.NullMarked;

/// One untrusted approval (2av). [Voter#cast] rebuilds the signed text from the proposal and the
/// drawing. Each signer has to approve the same command in the same ballot.
@NullMarked
public final class Approval {
  static final int BYTES = 1 + Identity.SIGNATURE_BYTES;

  private final byte[] bytes;

  /// Copy an approval for delivery to a voter.
  ///
  /// @param bytes voter number followed by both signatures in [Identity#sign] order
  public Approval(byte[] bytes) {
    if (bytes.length != BYTES) {
      throw new IllegalArgumentException("Invalid BPCon approval size");
    }
    this.bytes = bytes.clone();
  }

  /// {@return a copy of the voter number and both signatures}
  public byte[] bytes() {
    return bytes.clone();
  }
}
