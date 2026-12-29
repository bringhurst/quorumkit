package org.quorumkit.bpcon;

import java.util.HexFormat;
import org.jspecify.annotations.NullMarked;

/// Both public keys for one seat. Check ownership and validity at enrollment. The Registry keeps
/// the keys in this order when it computes the seat's SHA3-512 fingerprint.
///
/// @param ed25519 32 raw bytes in hexadecimal
/// @param mlDsa65 1,952 raw bytes in hexadecimal
@NullMarked
public record VoterKey(String ed25519, String mlDsa65) {
  static final int BYTES = 32 + 1952;

  /// Check the lengths and give each key one spelling.
  ///
  /// @param ed25519 Ed25519 public key in hexadecimal
  /// @param mlDsa65 ML-DSA-65 public key in hexadecimal
  /// @throws IllegalArgumentException for a bad length or digit
  public VoterKey(String ed25519, String mlDsa65) {
    if (ed25519.length() != 2 * 32 || mlDsa65.length() != 2 * 1952) {
      throw new IllegalArgumentException("Expected an Ed25519 key and an ML-DSA-65 key");
    }

    var format = HexFormat.of();
    this.ed25519 = format.formatHex(format.parseHex(ed25519));
    this.mlDsa65 = format.formatHex(format.parseHex(mlDsa65));
  }

  byte[] bytes() {
    return HexFormat.of().parseHex(ed25519 + mlDsa65);
  }
}
