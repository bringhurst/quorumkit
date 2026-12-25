package org.quorumkit.bpcon;

import org.jspecify.annotations.NullMarked;

/// A name to put to a vote in one ballot. The voter checks the exact bytes against the shop's
/// customer orders before approving the proposal.
@NullMarked
public final class Proposal {
  private final long round;
  private final byte[] value;

  /// Copy the proposed command.
  ///
  /// @param round nonzero unsigned ballot
  /// @param value up to 1,024 bytes in the verifier's encoding
  public Proposal(long round, byte[] value) {
    if (round == 0 || value.length > 1024) {
      throw new IllegalArgumentException("Invalid BPCon proposal");
    }

    this.round = round;
    this.value = value.clone();
  }

  /// {@return the ballot for this proposal}
  public long round() {
    return round;
  }

  /// {@return a copy of the command}
  public byte[] value() {
    return value.clone();
  }
}
