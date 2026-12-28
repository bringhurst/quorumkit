package org.quorumkit.swim;

import org.jspecify.annotations.NullMarked;

/// What did A hear about C? Only C can advance its incarnation. A newer incarnation wins.
///
/// @param subject node the report describes
/// @param incarnation version of the subject's identity
/// @param state health at this incarnation
@NullMarked
public record Report(long subject, long incarnation, Health state) {
  /// States in order of increasing priority at the same incarnation.
  public enum Health {
    /// The subject joined or answered a suspicion.
    ALIVE,
    /// An observer missed a reply.
    SUSPECT,
    /// A suspicion timer expired.
    DEAD,
    /// The subject announced its departure.
    LEFT
  }
}
