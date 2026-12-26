package org.quorumkit.paxos;

import java.io.IOException;
import java.io.UncheckedIOException;
import java.util.Collections;
import java.util.IdentityHashMap;
import java.util.Optional;
import java.util.Set;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.internal.FileLease;

/// Two leaders reopen the same promise. Which one gets the next ballot? Give just one replica the
/// store from its first load through its last save. A file store also has to exclude another object
/// or process opening the same path.
@NullMarked
public final class StoreLease implements AutoCloseable {
  private static final Set<Object> ACTIVE = Collections.newSetFromMap(new IdentityHashMap<>());

  private final Object store;
  private final Optional<FileLease> file;

  private boolean closed;

  /// Borrow a disk for a driver. Hold the lease from before the first load until after the last
  /// save. The built-in replicas take this lease themselves.
  ///
  /// @param store disk for one peer
  /// @throws IOException if the file lock fails
  /// @throws IllegalStateException if another driver holds this store
  public StoreLease(Store store) throws IOException {
    this((Object) store);
  }

  StoreLease(Journal journal) throws IOException {
    this((Object) journal);
  }

  private StoreLease(Object store) throws IOException {
    this.store = store;
    synchronized (ACTIVE) {
      if (!ACTIVE.add(store)) {
        throw new IllegalStateException("Paxos store already open");
      }
    }

    try {
      file = store instanceof FileStore disk ? Optional.of(disk.lock()) : Optional.empty();
    } catch (IOException | RuntimeException | Error failure) {
      synchronized (ACTIVE) {
        ACTIVE.remove(store);
      }
      throw failure;
    }
  }

  /// Release the disk for another driver. Closing twice has no effect.
  @Override
  public synchronized void close() {
    if (closed) {
      return;
    }
    closed = true;

    try {
      if (file.isPresent()) {
        file.orElseThrow().close();
      }
    } catch (IOException failure) {
      throw new UncheckedIOException(failure);
    } finally {
      synchronized (ACTIVE) {
        ACTIVE.remove(store);
      }
    }
  }
}
