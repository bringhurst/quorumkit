package org.quorumkit.abd;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.channels.ClosedChannelException;
import java.nio.channels.FileChannel;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.NoSuchFileException;
import java.nio.file.Path;
import java.nio.file.StandardOpenOption;
import java.util.HashSet;
import java.util.Optional;
import java.util.Set;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.internal.AtomicFile;

/// Can two writers reserve the same counter? Give one register a private local directory. Keep it
/// locked until the last handle closes. The file system must support file locks, atomic replacement
/// and directory sync. The host must prevent rollback and use of the same identity on another disk.
///
/// Close the register first. Keep the store open to restart on the same disk. Every process that
/// uses this directory must honor the lock. Leave the lock file in place between runs.
@NullMarked
public final class FileStore extends Store implements AutoCloseable {
  // The native record holds two values, two names and fixed fields. Allow eight more bytes for
  // the publication number. Reject oversized files before reading them into memory.
  private static final int LIMIT = Long.BYTES + 2 * 65536 + 2 * 255 + 256;

  // On some systems closing a second channel for the same lock file releases the first lock too.
  // Check ownership in this JVM before opening the channel. See java.nio.channels.FileLock.
  private static final Set<Path> OWNERS = new HashSet<>();

  private final AtomicFile image;
  private final Path directory;
  private final FileChannel owner;

  /// Lock an existing directory reserved for this peer.
  ///
  /// @param directory private directory for the register image and its lock file
  /// @throws IOException if the directory cannot be opened or another process owns the lock
  public FileStore(Path directory) throws IOException {
    this.directory = directory.toRealPath();
    image = new AtomicFile(this.directory.resolve("image"));
    owner = lock(this.directory);
  }

  private static FileChannel lock(Path directory) throws IOException {
    synchronized (OWNERS) {
      if (!OWNERS.add(directory)) {
        throw new IOException("Register directory already open");
      }
    }

    try {
      var channel =
          FileChannel.open(
              directory.resolve("lock"),
              StandardOpenOption.CREATE,
              StandardOpenOption.WRITE,
              LinkOption.NOFOLLOW_LINKS);
      try {
        if (channel.tryLock() == null) {
          throw new IOException("Register directory locked by another process");
        }
        return channel;
      } catch (IOException | RuntimeException | Error failure) {
        channel.close();
        throw failure;
      }
    } catch (IOException | RuntimeException | Error failure) {
      synchronized (OWNERS) {
        OWNERS.remove(directory);
      }
      throw failure;
    }
  }

  @Override
  public synchronized Optional<Image> load() throws IOException {
    if (!owner.isOpen()) {
      throw new ClosedChannelException();
    }

    try (var input = Files.newInputStream(image.path(), LinkOption.NOFOLLOW_LINKS)) {
      var bytes = input.readNBytes(LIMIT + 1);
      if (bytes.length <= Long.BYTES || bytes.length > LIMIT) {
        throw new IOException("Invalid register image length");
      }

      var record = ByteBuffer.wrap(bytes);
      long generation = record.getLong();
      if (generation <= 0) {
        throw new IOException("Invalid publication number");
      }

      var body = new byte[record.remaining()];
      record.get(body);
      return Optional.of(new Image(generation, body));
    } catch (NoSuchFileException missing) {
      return Optional.empty();
    }
  }

  @Override
  public synchronized void save(Image next) throws IOException {
    long current = load().map(Image::generation).orElse(0L);
    if (next.generation() - 1 != current) {
      throw new IOException("Unexpected register generation");
    }

    var body = next.bytes();
    if (body.length == 0 || body.length > LIMIT - Long.BYTES) {
      throw new IOException("Invalid register image length");
    }
    var record = ByteBuffer.allocate(Long.BYTES + body.length);
    image.replace(record.putLong(next.generation()).put(body).array());
  }

  /// Release the directory lock after closing the register.
  ///
  /// @throws IllegalStateException if the register is still open
  /// @throws IOException if closing the lock file fails
  @Override
  public synchronized void close() throws IOException {
    checkFree();
    if (owner.isOpen()) {
      owner.close();
      synchronized (OWNERS) {
        OWNERS.remove(directory);
      }
    }
  }
}
