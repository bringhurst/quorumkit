package org.quorumkit.raft;

import org.jspecify.annotations.NullMarked;

/// The result at this exact log position. Later entries may already have changed the state.
@NullMarked
public record Applied<R>(CommitPosition position, R result) {}
