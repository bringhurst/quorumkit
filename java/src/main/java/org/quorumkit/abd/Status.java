package org.quorumkit.abd;

import java.util.Optional;
import org.jspecify.annotations.NullMarked;

/// A local observation. Use a read to learn the name from a majority.
///
/// @param local tag on this peer's disk
/// @param phase what the local caller is waiting for
/// @param pending request awaiting replies, if any
@NullMarked
public record Status(Tag local, Phase phase, Optional<Request> pending) {
  /// The server can answer other peers in every phase.
  public enum Phase {
    /// Ready to accept a new call.
    IDLE,
    /// Waiting to select a pair.
    QUERY,
    /// Waiting for a majority to acknowledge the pair.
    COPY
  }
}
