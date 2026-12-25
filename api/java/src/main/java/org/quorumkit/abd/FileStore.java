package org.quorumkit.abd;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.channels.ClosedChannelException;
import java.nio.file.Path;
import java.util.Optional;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.internal.AtomicFile;
import org.quorumkit.internal.FileLease;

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

  private final AtomicFile image;
  private final FileLease owner;

  /// Lock an existing directory reserved for this peer.
  ///
  /// @param directory private directory for the register image and its lock file
  /// @throws IOException if the directory cannot be opened or another process owns the lock
  public FileStore(Path directory) throws IOException {
    var home = directory.toRealPath();
    image = new AtomicFile(home.resolve("image"));
    owner = new FileLease(home.resolve("lock"));
  }

  @Override
  public synchronized Optional<Image> load() throws IOException {
    checkOpen();
    return decode(image.recover(LIMIT));
  }

  private void checkOpen() throws ClosedChannelException {
    if (!owner.isOpen()) {
      throw new ClosedChannelException();
    }
  }

  private static Optional<Image> decode(Optional<byte[]> bytes) throws IOException {
    if (bytes.isEmpty()) {
      return Optional.empty();
    }

    var record = ByteBuffer.wrap(bytes.orElseThrow());
    if (record.remaining() <= Long.BYTES) {
      throw new IOException("Invalid register image length");
    }

    long generation = record.getLong();
    if (generation <= 0) {
      throw new IOException("Invalid publication number");
    }

    var body = new byte[record.remaining()];
    record.get(body);
    return Optional.of(new Image(generation, body));
  }

  @Override
  public synchronized void save(Image next) throws IOException {
    checkOpen();
    long current = decode(image.read(LIMIT)).map(Image::generation).orElse(0L);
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
    owner.close();
  }
}
