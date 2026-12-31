package org.quorumkit.paxos;

import org.jspecify.annotations.NullMarked;

/// A issues two commands and misses the first decision. A has spent both slots. A follower can save
/// only the prefix it has delivered. Neither can advance a cut through the hole.
@NullMarked
record CheckpointPolicy(int reserve) {
  CheckpointPolicy {
    if (reserve < 1 || reserve >= Paxos.MAX_SLOTS) {
      throw new IllegalArgumentException("Reserve 1 to 65535 slots in a Paxos window");
    }
  }

  boolean low(Status status) {
    // A cut at the absolute limit cannot buy another slot. Leave exhaustion
    // to the driver so the caller can still use the last legal position.
    if (status.lastOpen() == Long.MAX_VALUE) {
      return false;
    }

    long high = status.issued().orElse(status.delivered());
    return status.lastOpen() - high <= reserve;
  }

  boolean due(Status status) {
    return status.delivered() > status.cut() && low(status);
  }
}
