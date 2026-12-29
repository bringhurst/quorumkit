package org.quorumkit.bpcon;

import org.jspecify.annotations.NullMarked;

/// The winner of one drawing. Keep the drawing with the value when handing it to another caller.
///
/// @param <T> the application's command type
@NullMarked
public sealed interface VerifiedDecision<T> permits Verifier.Checked {
  /// {@return the trusted drawing that matched the certificate}
  Drawing drawing();

  /// {@return the unsigned ballot in which the voters signed}
  long round();

  /// {@return the winning command decoded by the application's codec}
  T value();
}
