package org.quorumkit.paxos;

import org.jspecify.annotations.NullMarked;

/// The peer has applied the requested marker and possibly more commands in the same prefix.
///
/// @param <S> application state
/// @param barrier ticket that won its slot
/// @param through last slot applied here
/// @param state immutable state through that slot
@NullMarked
public record ReadResult<S>(ReadBarrier barrier, long through, S state) {}
