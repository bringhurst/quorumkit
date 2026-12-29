package org.quorumkit.sharding;

import org.jspecify.annotations.NullMarked;

/// A request uses the term of the group that owned the key when the sender looked it up.
///
/// @param group target replica group
/// @param generation assignment epoch for the key
/// @param term Raft term in the target group
@NullMarked
public record Route(long group, long generation, long term) {}
