package org.quorumkit.raft;

import java.util.Optional;
import org.jspecify.annotations.NullMarked;

/// What did the leader queue for its followers? These unsigned counts start at zero on each open. A
/// decoded reply can be late or negative. Check [Replica#installations()] on the receiver for
/// activation.
///
/// @param encoded whole native snapshot packets, one per destination
/// @param requestBytes total packet bytes including route and term
/// @param peakRequestBytes largest encoded packet in bytes
/// @param retries packets repeating a cut on one replication row
/// @param retryBytes subset of request bytes spent on retries
/// @param outstanding calls the host has yet to complete
/// @param replies calls completed with a decoded reply
/// @param noReply calls completed without a reply or with a malformed one
/// @param paced rate checks that deferred an offer before encoding
/// @param saturated at least one total stopped at the largest unsigned long
/// @param latest last cut encoded on this open
@NullMarked
public record SnapshotTransfers(
    long encoded,
    long requestBytes,
    long peakRequestBytes,
    long retries,
    long retryBytes,
    long outstanding,
    long replies,
    long noReply,
    long paced,
    boolean saturated,
    Optional<Diagnostics.Position> latest) {
  static SnapshotTransfers empty() {
    return new SnapshotTransfers(
        0, 0, 0, 0, 0, 0, 0, 0, 0, /* saturated= */ false, Optional.empty());
  }
}
