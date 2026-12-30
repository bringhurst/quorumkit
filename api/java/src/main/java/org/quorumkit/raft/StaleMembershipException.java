package org.quorumkit.raft;

import org.jspecify.annotations.NullMarked;

/// The leader could not use the approved voter list. No configuration entry was added. Read the
/// current [Membership] and get a new approval before trying another change.
@NullMarked
public final class StaleMembershipException extends RejectedException {
  private static final long serialVersionUID = 1L;

  StaleMembershipException() {
    super("Read the current voter list and check the approval again");
  }
}
