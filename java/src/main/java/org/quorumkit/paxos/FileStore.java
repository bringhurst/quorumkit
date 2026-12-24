package org.quorumkit.paxos;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.channels.FileChannel;
import java.nio.file.Files;
import java.nio.file.NoSuchFileException;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.nio.file.StandardOpenOption;
import java.util.Optional;
import org.jspecify.annotations.NullMarked;

/// What can survive a power cut halfway through a write? Write a sibling first. The old name still
/// points to the last complete image until the replacement reaches disk.
@NullMarked
final class FileStore implements Store {
  private final Path file;
  private final Path directory;

  FileStore(Path path) {
    file = path.toAbsolutePath();
    var parent = file.getParent();
    if (parent == null) {
      throw new IllegalArgumentException("Choose a file inside a directory");
    }

    directory = parent;
  }

  @Override
  public Optional<byte[]> load() throws IOException {
    try {
      return Optional.of(Files.readAllBytes(file));
    } catch (NoSuchFileException missing) {
      return Optional.empty();
    }
  }

  @Override
  public void save(byte[] image) throws IOException {
    var next = Files.createTempFile(directory, ".paxos-", ".tmp");
    try {
      try (var output = FileChannel.open(next, StandardOpenOption.WRITE)) {
        var bytes = ByteBuffer.wrap(image);
        while (bytes.hasRemaining()) {
          output.write(bytes);
        }

        output.force(true);
      }

      Files.move(next, file, StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
      try (var parent = FileChannel.open(directory, StandardOpenOption.READ)) {
        parent.force(true);
      }
    } finally {
      Files.deleteIfExists(next);
    }
  }
}
