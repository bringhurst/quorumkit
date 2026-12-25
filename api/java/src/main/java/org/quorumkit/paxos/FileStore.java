package org.quorumkit.paxos;

import java.io.IOException;
import java.nio.file.Path;
import java.util.Locale;
import java.util.Optional;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.internal.AtomicFile;
import org.quorumkit.internal.FileLease;

/// Keep the promise, votes and any checkpoint at one path.
@NullMarked
final class FileStore implements Store {
  private final AtomicFile file;
  private final Path lock;

  FileStore(Path path) {
    file = new AtomicFile(path);
    var name = file.path().getFileName();
    if (name == null || name.toString().toLowerCase(Locale.ROOT).endsWith(".lock")) {
      throw new IllegalArgumentException("Reserve .lock names for the store lock");
    }
    lock = file.path().resolveSibling(name + ".lock");
  }

  FileLease lock() throws IOException {
    return new FileLease(lock);
  }

  @Override
  public Optional<byte[]> load() throws IOException {
    return file.recover(Paxos.MAX_GENERATION_BYTES + Header.MAX_OVERHEAD);
  }

  @Override
  public void save(byte[] image) throws IOException {
    file.replace(image);
  }
}
