package org.quorumkit.bpcon;

import org.jspecify.annotations.NullMarked;

/// One untrusted approval (2av). [Voter#cast] rebuilds the signed text from the proposal and the
/// drawing. Each signer has to approve the same command in the same ballot.
@NullMarked
public final class Approval {
  private final byte[] bytes;

  /// Copy an approval for delivery to a voter.
  ///
  /// @param bytes voter number followed by the 64-byte signature
  public Approval(byte[] bytes) {
    if (bytes.length != 65) {
      throw new IllegalArgumentException("Invalid BPCon approval size");
    }
    this.bytes = bytes.clone();
  }

  /// {@return a copy of the voter number and signature}
  public byte[] bytes() {
    return bytes.clone();
  }
}
