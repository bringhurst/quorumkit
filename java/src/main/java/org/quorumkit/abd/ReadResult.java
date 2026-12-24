package org.quorumkit.abd;

import org.jspecify.annotations.NullMarked;

/// The pair a reader picked and copied to a majority. A server can already have a newer pair.
///
/// @param <T> type of value stored on the sign
/// @param request completed read
/// @param tag version of this answer
/// @param value name to return to the reader
@NullMarked
public record ReadResult<T>(Request request, Tag tag, T value) {}
