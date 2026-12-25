package org.quorumkit.internal;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.channels.FileChannel;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.NoSuchFileException;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.nio.file.StandardOpenOption;
import java.util.Optional;
import org.jspecify.annotations.NullMarked;

/// What survives a power cut halfway through a write? Write a sibling first. Sync its contents
/// before switching names, then sync the directory before the host releases a reply.
@NullMarked
public final class AtomicFile {
  @FunctionalInterface
  interface Sync {
    void force(FileChannel channel) throws IOException;
  }

  private final Path file;
  private final Path directory;
  private final Sync sync;

  /// Choose a destination on a file system with atomic rename and directory sync.
  ///
  /// @param path file inside an existing directory
  public AtomicFile(Path path) {
    this(path, channel -> channel.force(true));
  }

  AtomicFile(Path path, Sync sync) {
    this.sync = sync;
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

  /// Make the current name durable before recovery. A previous owner may have stopped after rename
  /// and before syncing the directory. The image itself was synced before rename.
  ///
  /// @param limit largest legal image in bytes
  /// @return the recovered bytes, empty if the file is missing
  /// @throws IOException if the sync fails or the image is unreadable or too large
  public Optional<byte[]> recover(int limit) throws IOException {
    syncDirectory();
    return read(limit);
  }

  /// Inspect the current generation between writes by the same owner.
  ///
  /// @param limit largest legal image in bytes
  /// @return the current bytes, empty if the file is missing
  /// @throws IOException if the image is unreadable or too large
  public Optional<byte[]> read(int limit) throws IOException {
    try (var input = Files.newInputStream(file, LinkOption.NOFOLLOW_LINKS)) {
      var bytes = input.readNBytes(Math.incrementExact(limit));
      if (bytes.length > limit) {
        throw new IOException("Image exceeds the store limit");
      }
      return Optional.of(bytes);
    } catch (NoSuchFileException missing) {
      return Optional.empty();
    }
  }

  private void syncDirectory() throws IOException {
    try (var parent = FileChannel.open(directory, StandardOpenOption.READ)) {
      sync.force(parent);
    }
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

        sync.force(output);
      }

      Files.move(next, file, StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
      syncDirectory();
    } finally {
      Files.deleteIfExists(next);
    }
  }
}
