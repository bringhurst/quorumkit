package org.quorumkit.internal;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.channels.FileChannel;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.nio.file.StandardOpenOption;
import org.jspecify.annotations.NullMarked;

/// What survives a power cut halfway through a write? Write a sibling first. Sync its contents
/// before switching names, then sync the directory before the host releases a reply.
@NullMarked
public final class AtomicFile {
  private final Path file;
  private final Path directory;

  /// Choose a destination on a file system with atomic rename and directory sync.
  ///
  /// @param path file inside an existing directory
  public AtomicFile(Path path) {
    file = path.toAbsolutePath();
    var parent = file.getParent();
    if (parent == null) {
      throw new IllegalArgumentException("Choose a file inside a directory");
    }

    directory = parent;
  }

  /// {@return the path of the last published image}
  public Path path() {
    return file;
  }

  /// Publish one complete generation. The host serializes writers.
  ///
  /// @param image bytes to save
  /// @throws IOException if publication failed or its outcome is unknown
  public void replace(byte[] image) throws IOException {
    var next = Files.createTempFile(directory, ".quorumkit-", ".tmp");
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
