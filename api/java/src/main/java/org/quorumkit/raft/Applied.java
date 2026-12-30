package org.quorumkit.raft;

import org.jspecify.annotations.NullMarked;

/// The result at this exact log position. Later entries may already have changed the state.
///
/// @param <R> result type chosen by the state machine
/// @param position the entry a follower must apply before [Replica#readAtLeast] can return
/// @param result answer produced when this entry was applied
@NullMarked
public record Applied<R>(CommitPosition position, R result) {}
