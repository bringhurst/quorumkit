package org.quorumkit.bpcon;

import java.util.List;
import org.jspecify.annotations.NullMarked;

/// An untrusted set of BPCon votes. Anyone can hand you these bytes. Only [Verifier#verify] can
/// establish what they prove.
@NullMarked
public final class Certificate {
  /// Largest receipt with all 64 signature pairs and a full command.
  public static final int MAX_BYTES = Vote.MAX_TEXT_BYTES + 64 * (1 + Identity.SIGNATURE_BYTES);

  private final byte[] bytes;

  /// Copy the encoded receipt for later verification.
  ///
  /// @param bytes signer count, vote body and signatures in voter order
  /// @throws IllegalArgumentException if the receipt exceeds [#MAX_BYTES]
  public Certificate(byte[] bytes) {
    if (bytes.length > MAX_BYTES) {
      throw new IllegalArgumentException("BPCon receipt too large");
    }
    this.bytes = bytes.clone();
  }

  /// Pack votes for the same command in the same ballot. Check the result with [Verifier#verify]
  /// before using it. Packing leaves the voter order, quorum and signatures for the verifier.
  ///
  /// @param votes one to 64 votes in increasing voter order
  /// @return an untrusted receipt
  /// @throws RefusalException if the votes cannot share a common body
  public static Certificate pack(List<Vote> votes) {
    return new Certificate(NativeVoter.pack(votes));
  }

  /// {@return a copy of the untrusted bytes}
  public byte[] bytes() {
    return bytes.clone();
  }
}
