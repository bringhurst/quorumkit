package org.quorumkit.coordination;

import org.jspecify.annotations.NullMarked;

/// One registration, election term or lock acquisition. Closing the handle removes only this
/// ticket. Deleting and recreating a path changes its version.
@NullMarked
public final class Registration implements AutoCloseable {
  private final Node<?> node;
  private final Version version;
  private volatile boolean closed;

  Registration(Node<?> node, Version version) {
    this.node = node;
    this.version = version;
  }

  /// {@return the full path assigned to this ticket, including its sequence number}
  public String path() {
    return node.path();
  }

  /// Match a directory entry to the original ticket in this tree. An edit or a second creation at
  /// the same path changes the version in the directory. Use [#isLive()] for a fresh check.
  ///
  /// @return the version from the creation receipt, available even after close
  public Version version() {
    return version;
  }

  /// Install this increasing creation revision at the protected resource before doing work.
  ///
  /// @return the creation revision of this ticket, unchanged by later updates to its value
  public long fencingToken() {
    return version.creationRevision();
  }

  /// Confirm that this exact registration remains visible. It can expire after the check.
  ///
  /// @return `true` if the handle is open and the ticket still has its original version. Editing
  ///   the ticket or replacing it at the same path makes this check fail.
  /// @throws IllegalStateException if the session cannot read the ticket
  /// @throws InterruptedException if interrupted during the check
  public boolean isLive() throws InterruptedException {
    return isLive(node.session.deadline(Session.DEFAULT_REQUEST_TIMEOUT));
  }

  boolean isLive(Deadline deadline) throws InterruptedException {
    return !closed
        && node.session
            .observe(path(), -1, deadline.remaining())
            .value()
            .filter(current -> current.version().equals(version))
            .isPresent();
  }

  /// Delete the ticket if its version still matches. Closing twice is safe. Expiry releases the
  /// ticket too. An interrupted delete closes the session and restores the interrupt flag.
  ///
  /// @throws IllegalStateException if the session is suspended. Call [Session#resume()] before
  ///   trying again.
  @Override
  public synchronized void close() {
    var state = node.session.state();
    if (closed || state == Session.State.CLOSED || state == Session.State.EXPIRED) {
      return;
    }

    try {
      node.delete(version);
      closed = true;
    } catch (IllegalStateException failure) {
      // The delete may be our first contact with the service since expiry.
      if (node.session.state() != Session.State.EXPIRED) {
        throw failure;
      }
    } catch (InterruptedException interrupted) {
      try {
        node.session.close();
      } finally {
        Thread.currentThread().interrupt();
      }
    }
  }
}
