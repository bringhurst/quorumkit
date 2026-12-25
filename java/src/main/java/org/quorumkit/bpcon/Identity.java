package org.quorumkit.bpcon;

import java.io.IOException;
import java.security.GeneralSecurityException;
import java.util.Optional;
import org.jspecify.annotations.NullMarked;

/// Who can sign for seat A after a power cut? Tie both signing keys to the latest disk. The voter
/// borrows this identity until close. The host must prevent a second owner of either key or disk,
/// including on another machine. Stop if the latest image is in doubt. Never create a replacement
/// for a lost image.
///
/// Calls run on the voter's thread. Keep callbacks out of the voter until the method returns.
@NullMarked
public abstract class Identity {
  /// Largest image with a vote and sixteen approvals.
  public static final int MAX_IMAGE_BYTES = 21983;

  /// Ed25519 followed by ML-DSA-65.
  public static final int SIGNATURE_BYTES = 64 + 3309;

  private final VoterKey key;
  private boolean open;

  /// Bind both enrolled keys to one drawing's storage.
  ///
  /// @param key trusted public keys for this voter
  protected Identity(VoterKey key) {
    this.key = key;
  }

  /// Read the latest complete image. Only a new identity may start with an empty disk.
  ///
  /// @return the last published image, up to [#MAX_IMAGE_BYTES] bytes
  /// @throws IOException if the image is unreadable or might be stale
  protected abstract Optional<byte[]> load() throws IOException;

  /// Atomically replace the image. Wait for stable storage before returning.
  ///
  /// @param image a private copy of the new image
  /// @throws IOException if the write failed or its outcome is unknown
  protected abstract void save(byte[] image) throws IOException;

  /// Sign the exact statement for the image just published with both keys. Use pure ML-DSA-65 with
  /// an empty context.
  ///
  /// @param text a private copy including the voter number
  /// @return the 64-byte Ed25519 signature followed by the 3,309-byte ML-DSA-65 signature
  /// @throws GeneralSecurityException if either signature failed
  protected abstract byte[] sign(byte[] text) throws GeneralSecurityException;

  final synchronized void checkFree() {
    if (open) {
      throw new IllegalStateException("BPCon identity already open");
    }
  }

  final synchronized int acquire(Drawing drawing) {
    checkFree();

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
