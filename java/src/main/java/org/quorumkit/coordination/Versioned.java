package org.quorumkit.coordination;

import org.jspecify.annotations.NullMarked;

/// A value and the version seen in the same quorum read.
///
/// @param <T> type of the decoded value
/// @param value contents at the time of the read
/// @param version token to pass to a conditional update or deletion
@NullMarked
public record Versioned<T>(T value, Version version) {}
