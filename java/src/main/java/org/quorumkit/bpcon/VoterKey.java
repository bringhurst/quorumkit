package org.quorumkit.bpcon;

import java.util.HexFormat;
import org.jspecify.annotations.NullMarked;

/// A trusted voter's raw Ed25519 public key. Check ownership and validity at enrollment.
///
/// @param hex 32 bytes written as 64 hexadecimal digits
@NullMarked
public record VoterKey(String hex) {
  /// Check the length and give each key one spelling.
  ///
  /// @param hex raw public key in hexadecimal
  /// @throws IllegalArgumentException for a bad length or digit
  public VoterKey(String hex) {
    if (hex.length() != 64) {
      throw new IllegalArgumentException("Expected 32 bytes for an Ed25519 public key");
    }
    var format = HexFormat.of();
    this.hex = format.formatHex(format.parseHex(hex));
  }

  byte[] bytes() {
    return HexFormat.of().parseHex(hex);
  }
}
