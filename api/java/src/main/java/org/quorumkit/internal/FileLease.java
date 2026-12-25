package org.quorumkit.internal;

import java.io.IOException;
import java.nio.channels.FileChannel;
import java.nio.file.FileAlreadyExistsException;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.nio.file.StandardOpenOption;
import java.nio.file.attribute.BasicFileAttributes;
import java.util.HashSet;
import java.util.Set;
import org.jspecify.annotations.NullMarked;

/// Can a rejected second open release the first owner's lock? On some systems closing either
/// channel for a file can release every lock this process holds on it. See
/// [java.nio.channels.FileLock]. Check the file identity in this JVM before opening another
/// channel. Two spellings can name the same file.
@NullMarked
public final class FileLease implements AutoCloseable {
  private static final Set<Object> OWNERS = new HashSet<>();

  private final Object key;
  private final FileChannel channel;

  /// Lock a permanent file in an existing local directory. All owners must use this path.
  ///
  /// @param file name reserved for the lock, separate from the image that changes on each save
  /// @throws IOException if the lock is busy or unavailable
  public FileLease(Path file) throws IOException {
    try {
      Files.createFile(file);
    } catch (FileAlreadyExistsException present) {
      // Every restart uses the same lock file.
    }

    var attributes =
        Files.readAttributes(file, BasicFileAttributes.class, LinkOption.NOFOLLOW_LINKS);
    var identity = attributes.fileKey();
    if (!attributes.isRegularFile() || identity == null) {
      throw new IOException("Use a regular lock file on a file system with stable file keys");
    }

    key = identity;
    synchronized (OWNERS) {
      if (!OWNERS.add(key)) {
        throw new IOException("Store already open");
      }
    }

    try {
      channel = acquire(file);
    } catch (IOException | RuntimeException | Error failure) {
      synchronized (OWNERS) {
        OWNERS.remove(key);
      }
      throw failure;
    }
  }

  private static FileChannel acquire(Path path) throws IOException {
    var channel = FileChannel.open(path, StandardOpenOption.WRITE, LinkOption.NOFOLLOW_LINKS);
    try {
      if (channel.tryLock() == null) {
        throw new IOException("Store locked by another process");
      }
      return channel;
    } catch (IOException | RuntimeException | Error failure) {
      channel.close();
      throw failure;
    }
  }

  /// {@return whether the lock channel is still open}
  public boolean isOpen() {
    return channel.isOpen();
  }

  /// Release the lock. Leave the lock file in place across restarts.
  ///
  /// @throws IOException if closing the channel fails
  @Override
  public synchronized void close() throws IOException {
    if (channel.isOpen()) {
      channel.close();
      synchronized (OWNERS) {
        OWNERS.remove(key);
      }
    }
  }
}
