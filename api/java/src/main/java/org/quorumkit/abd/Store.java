package org.quorumkit.abd;

import java.io.IOException;
import java.util.Optional;
import org.jspecify.annotations.NullMarked;

/// One register peer's disk. A register borrows the store until it closes. Prevent another process
/// from opening the same disk or using a copy of this identity. Protect the last published
/// generation against rollback. Throw if the disk is damaged.
@NullMarked
public abstract class Store {
  private boolean open;

  /// Create a store for one peer.
  protected Store() {}

  /// {@return an initially empty store for tests that lasts as long as this object}
  public static Store inMemory() {
    return new Store() {
      private Optional<Image> current = Optional.empty();

      @Override
      public Optional<Image> load() {
        return current;
      }

      @Override
      public void save(Image image) throws IOException {
        if (image.generation() != current.map(Image::generation).orElse(0L) + 1) {
          throw new IOException("Unexpected register generation");
        }
        current = Optional.of(image);
      }
    };
  }

  final synchronized void checkFree() {
    if (open) {
      throw new IllegalStateException("Register store already open");
    }
  }

  final synchronized void acquire() {
    checkFree();
    open = true;
  }

  final synchronized void release() {
    open = false;
  }

  /// Read the current generation and its complete image.
  ///
  /// @return the last committed image, empty only at first creation
  /// @throws IOException if the image cannot be read
  public abstract Optional<Image> load() throws IOException;

  /// Atomically publish the next generation. Keep the previous complete image until the replacement
  /// is durable. Reopen after a failed write to discover which one survived.
  ///
  /// @param image next generation, starting at one
  /// @throws IOException if persistence failed or its outcome is unknown
  public abstract void save(Image image) throws IOException;

  /// A complete C++ register image and its publication number.
  public static final class Image {
    private final long generation;
    private final byte[] bytes;

    /// Restore an image from disk.
    ///
    /// @param generation positive publication number
    /// @param bytes complete encoded image
    public Image(long generation, byte[] bytes) {
      if (generation < 1) {
        throw new IllegalArgumentException("Invalid register generation");
      }
      this.generation = generation;
      this.bytes = bytes.clone();
    }

    /// {@return the number of this generation}
    public long generation() {
      return generation;
    }

    /// {@return a copy of the bytes to save}
    public byte[] bytes() {
      return bytes.clone();
    }
  }
}
