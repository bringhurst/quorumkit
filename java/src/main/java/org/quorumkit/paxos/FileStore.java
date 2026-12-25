package org.quorumkit.paxos;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.NoSuchFileException;
import java.nio.file.Path;
import java.util.Optional;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.internal.AtomicFile;

/// Keep a complete image of the promise and votes at one path.
@NullMarked
final class FileStore implements Store {
  private final AtomicFile file;

  FileStore(Path path) {
    file = new AtomicFile(path);
  }

  @Override
  public Optional<byte[]> load() throws IOException {
    try {
      return Optional.of(Files.readAllBytes(file.path()));
    } catch (NoSuchFileException missing) {
      return Optional.empty();
    }
  }

  @Override
  public void save(byte[] image) throws IOException {
    file.replace(image);
  }
}
