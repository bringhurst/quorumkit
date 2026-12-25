package org.quorumkit.abd;

import java.io.IOException;
import org.jspecify.annotations.NullMarked;

/// The write may have changed the sign. The peer can finish it after the caller leaves. Another
/// write creates a new operation and can overwrite a later name.
@NullMarked
public final class WriteUnknownException extends IOException {
  private static final long serialVersionUID = 1L;

  WriteUnknownException(Throwable cause) {
    super("The register may have accepted the write", cause);
  }
}
