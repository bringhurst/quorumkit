package org.quorumkit.bpcon;

import java.io.IOException;
import java.util.EnumMap;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.bpcon.VerificationException.Reason;

/// Every route finished without a verified receipt. A winner may already exist. Keep counts for the
/// operator. A cashier controls the contents of its reply and any transport error message.
@NullMarked
public final class NoDecisionException extends IOException {
  private static final long serialVersionUID = 1L;

  /// Routes that could not deliver a receipt.
  private final int unavailable;

  /// Receipts rejected by the verifier.
  private final EnumMap<Reason, Integer> rejected;

  NoDecisionException(int unavailable, EnumMap<Reason, Integer> rejected) {
    super("No cashier returned a verified BPCon receipt");
    this.unavailable = unavailable;
    this.rejected = new EnumMap<>(rejected);
  }

  /// {@return the number of routes that failed to deliver a receipt}
  public int unavailable() {
    return unavailable;
  }

  /// Count each rejected receipt once at the first failed check.
  ///
  /// @param reason the failed check
  /// @return the number of receipts rejected for this reason
  public int rejected(Reason reason) {
    return rejected.getOrDefault(reason, 0);
  }
}
