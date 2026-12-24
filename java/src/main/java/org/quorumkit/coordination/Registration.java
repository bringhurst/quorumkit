package org.quorumkit.coordination;

import java.util.concurrent.atomic.AtomicBoolean;
import org.jspecify.annotations.NullMarked;

/// One registration, election term or lock acquisition. Closing the handle removes only this
/// ticket. Deleting and recreating a path changes its version.
@NullMarked
public final class Registration implements AutoCloseable {
  private final Node<?> node;
  private final Version version;
  private final AtomicBoolean closed = new AtomicBoolean();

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
    return !closed.get()
        && node.find().filter(current -> current.version().equals(version)).isPresent();
  }

  @Override
  public void close() {
    if (closed.getAndSet(true) || node.session.state() != Session.State.CONNECTED) {
      return;
    }

    try {
      node.delete(version);
    } catch (InterruptedException interrupted) {
      node.session.close();
      Thread.currentThread().interrupt();
    }
  }
}
