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

  public String path() {
    return node.path();
  }

  /// Install this increasing creation revision at the protected resource before doing work.
  public long fence() {
    return version.created();
  }

  /// Confirm that this exact registration remains visible.
  public boolean live() throws InterruptedException {
    return live(node.session.deadline(Session.TIMEOUT));
  }

  boolean live(Deadline deadline) throws InterruptedException {
    return !closed
        && node.session
            .observe(path(), -1, deadline.remaining())
            .value()
            .filter(current -> current.version().equals(version))
            .isPresent();
  }

  /// Expiry releases the ticket. Resume a suspended session before retrying `close`.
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
