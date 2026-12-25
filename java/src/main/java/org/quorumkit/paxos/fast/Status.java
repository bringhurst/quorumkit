package org.quorumkit.paxos.fast;

import org.jspecify.annotations.NullMarked;

/// Local progress. Odd rounds are fast. Even rounds are classic. Compare round numbers with
/// [Long#compareUnsigned]. A zero means this voter has no such round.
///
/// @param promised highest promise on disk
/// @param accepted last round with a vote on disk
/// @param preparing round collecting promises here
/// @param open round with an invitation for direct proposals here
/// @param delivered whether this handle applied the decision
@NullMarked
public record Status(long promised, long accepted, long preparing, long open, boolean delivered) {}
