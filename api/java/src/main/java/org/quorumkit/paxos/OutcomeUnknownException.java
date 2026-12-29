package org.quorumkit.paxos;

import java.io.IOException;
import org.jspecify.annotations.NullMarked;

/// The proposer admitted the command and the caller lost the answer. Check the replicated receipt
/// before submitting another command. A later ballot can still choose this one.
@NullMarked
public final class OutcomeUnknownException extends IOException {
  private static final long serialVersionUID = 1L;

  OutcomeUnknownException(Throwable cause) {
    super("The command may have been chosen", cause);
  }
}
