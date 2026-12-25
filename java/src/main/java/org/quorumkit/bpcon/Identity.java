package org.quorumkit.bpcon;

import java.io.IOException;
import java.security.GeneralSecurityException;
import java.util.Optional;
import org.jspecify.annotations.NullMarked;

/// Who can sign for seat A after a power cut? Tie one signing key to its latest disk. The voter
/// borrows this identity until close. The host must prevent a second owner of the key and disk,
/// including on another machine. Stop if the latest image is in doubt. Never create a replacement
/// for a lost image.
///
/// Calls run on the voter's thread. Keep callbacks out of the voter until the method returns.
@NullMarked
public abstract class Identity {
  private final VoterKey key;
  private boolean open;

  /// Bind one enrolled Ed25519 key to one drawing's storage.
  ///
  /// @param key trusted public key for this voter
  protected Identity(VoterKey key) {
    this.key = key;
  }

  /// Read the latest complete image. Only a new identity may start with an empty disk.
  ///
  /// @return the last published image, up to 19,935 bytes
  /// @throws IOException if the image is unreadable or might be stale
  protected abstract Optional<byte[]> load() throws IOException;

  /// Atomically replace the image. Wait for stable storage before returning.
  ///
  /// @param image a private copy of the new image
  /// @throws IOException if the write failed or its outcome is unknown
  protected abstract void save(byte[] image) throws IOException;

  /// Sign the exact statement for the image just published.
  ///
  /// @param text a private copy including the voter number
  /// @return the 64-byte Ed25519 signature
  /// @throws GeneralSecurityException if signing failed
  protected abstract byte[] sign(byte[] text) throws GeneralSecurityException;

  final synchronized int acquire(Drawing drawing) {
    if (open) {
      throw new IllegalStateException("BPCon identity already open");
    }

    int peer = drawing.voters().indexOf(key);
    if (peer < 0) {
      throw new IllegalArgumentException("Missing BPCon voter");
    }

    open = true;
    return peer;
  }

  final synchronized void release() {
    open = false;
  }
}
