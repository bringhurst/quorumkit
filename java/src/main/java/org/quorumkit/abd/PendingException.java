package org.quorumkit.abd;

import org.jspecify.annotations.NullMarked;

/// The simulation ran out of packets before the call finished. A write can still take effect.
/// Restore connectivity, call [Simulation#retry] on the same peer and check the original request.
@NullMarked
public final class PendingException extends IllegalStateException {
  private static final long serialVersionUID = 1L;

  /// Peer that started the call.
  private final int peer;

  /// Request number reserved on that peer's disk.
  private final long sequence;

  PendingException(Request request) {
    super("Network empty with a pending call: " + request);
    peer = request.owner();
    sequence = request.sequence();
  }

  /// {@return the number of the call still waiting for replies}
  public Request request() {
    return new Request(peer, sequence);
  }
}
