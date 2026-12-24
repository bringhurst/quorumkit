package org.quorumkit.coordination;

import org.jspecify.annotations.NullMarked;

/// Two revisions identify a value. Recreating a path changes its birth revision, so a delayed
/// comparison cannot overwrite the new node even if both nodes contain the same bytes.
@NullMarked
public record Version(String path, long created, long changed) {}
