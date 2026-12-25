package org.quorumkit.abd;

import org.jspecify.annotations.NullMarked;

/// A majority saved this version or a later one.
///
/// @param request completed write
/// @param tag version reserved by this write
@NullMarked
public record WriteReceipt(Request request, Tag tag) {}
