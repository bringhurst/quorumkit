package org.quorumkit.abd;

import org.jspecify.annotations.NullMarked;

/// A call on one register. Match a completion to the request that started it.
///
/// @param owner peer where the customer began the call
/// @param sequence positive number reserved by the owner before sending a packet
@NullMarked
public record Request(int owner, long sequence) {}
