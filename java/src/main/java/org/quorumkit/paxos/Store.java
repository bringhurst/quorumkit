package org.quorumkit.paxos;

import java.io.IOException;
import java.nio.file.Path;
import java.util.Optional;
import org.jspecify.annotations.NullMarked;

/// One peer's last promise, checkpoint and live votes. Keep the store across restarts. Never roll
/// it back or give a second writer the same peer number. A replica borrows the store until close. A
/// custom store must exclude other objects and processes that can write to the same disk.
@NullMarked
public interface Store {
  /// Read the latest complete image. Only a new peer can start without one.
  ///
  /// @return the saved bytes or an empty result for a new peer
  /// @throws IOException if the image cannot be read
  Optional<byte[]> load() throws IOException;

  /// Replace the entire image atomically. Wait for it to survive a crash before returning. On
  /// failure, either complete image may survive. The replica stops before sending any packets.
  ///
  /// @param image complete replacement for the prior image
  /// @throws IOException if the write failed or its outcome is unknown
  void save(byte[] image) throws IOException;

  /// Use a file in a private local directory with file locks, atomic rename and directory sync. The
  /// replica locks a sibling with `.lock` added to the name. Leave that file in place across
  /// restarts. All writers must honor the same lock and path. Avoid links to either file.
  ///
  /// @param path file reserved for this peer, without a `.lock` suffix
  /// @return a store that syncs the file and its directory on each write
  static Store file(Path path) {
    return new FileStore(path);
  }

  /// Keep a simulated disk alive by passing the same object to each restart. The image disappears
  /// when the process exits.
  ///
  /// @return an empty in-memory store for one peer
  static Store memory() {
    return new Store() {
      private Optional<byte[]> saved = Optional.empty();

      @Override
      public Optional<byte[]> load() {
        return saved.map(byte[]::clone);
      }

      @Override
      public void save(byte[] image) {
        saved = Optional.of(image.clone());
      }
    };
  }
}
