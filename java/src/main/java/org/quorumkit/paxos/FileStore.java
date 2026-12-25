package org.quorumkit.paxos;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.LinkOption;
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
    try (var input = Files.newInputStream(file.path(), LinkOption.NOFOLLOW_LINKS)) {
      var bytes = input.readNBytes(Paxos.MAX_IMAGE_BYTES + 1);
      if (bytes.length > Paxos.MAX_IMAGE_BYTES) {
        throw new IOException("Paxos image exceeds the log limit");
      }
      return Optional.of(bytes);
    } catch (NoSuchFileException missing) {
      return Optional.empty();
    }
  }

  @Override
  public void save(byte[] image) throws IOException {
    file.replace(image);
  }
}
