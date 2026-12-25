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
final class StoreLease implements AutoCloseable {
  private static final Set<Store> ACTIVE = Collections.newSetFromMap(new IdentityHashMap<>());

  private final Store store;
  private final Optional<FileLease> file;

  StoreLease(Store store) throws IOException {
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

  @Override
  public void close() {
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
