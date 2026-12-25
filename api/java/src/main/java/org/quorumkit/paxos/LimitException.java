package org.quorumkit.paxos;

import org.jspecify.annotations.NullMarked;

/// The peer refused this call before changing its disk or assigning a slot. It can still serve
/// other voters and finish earlier work. Never clear a promise or reuse a slot to make room.
@NullMarked
public final class LimitException extends IllegalStateException {
  private static final long serialVersionUID = 1L;

  /// Which resource ran out?
  @NullMarked
  public enum Limit {
    /// This proposer has no higher ballot in its sequence.
    BALLOTS,
    /// The leader has filled the live window. A checkpoint can open more slots up to
    /// [Long#MAX_VALUE].
    SLOTS
  }

  /// Resource that prevented admission.
  private final Limit limit;

  /// Report a refusal before admission.
  ///
  /// @param limit resource the proposer exhausted
  public LimitException(Limit limit) {
    super(limit == Limit.BALLOTS ? "Paxos ballots exhausted" : "Paxos log full");
    this.limit = limit;
  }

  /// {@return the resource that prevented admission}
  public Limit limit() {
    return limit;
  }
}
