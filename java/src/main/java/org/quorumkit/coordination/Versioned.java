package org.quorumkit.coordination;

import org.jspecify.annotations.NullMarked;

/// A value and the version seen in the same quorum read.
@NullMarked
public record Versioned<T>(T value, Version version) {}
