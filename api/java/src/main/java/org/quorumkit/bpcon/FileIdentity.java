package org.quorumkit.bpcon;

import static java.nio.charset.StandardCharsets.US_ASCII;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.channels.ClosedChannelException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.security.GeneralSecurityException;
import java.security.InvalidKeyException;
import java.security.KeyFactory;
import java.security.PrivateKey;
import java.security.Signature;
import java.security.spec.X509EncodedKeySpec;
import java.util.HexFormat;
import java.util.Objects;
import java.util.Optional;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.internal.AtomicFile;
import org.quorumkit.internal.FileLease;

/// What if A loses its vote file? Keep a separate mark from the first save. A missing image then
/// stops A even if a caller tries to create it again.
///
/// Reserve a private local directory for this voter and drawing. Every writer must take the same
/// file lock. The disk must support atomic rename and directory sync. Protect the directory from
/// damage, copies and rollback. Losing the whole directory also loses the mark. In that case keep
/// the voter offline. The caller owns both signing keys and must prevent a second use elsewhere.
@NullMarked
public final class FileIdentity extends Identity implements AutoCloseable {
  private final PrivateKey ed25519;
  private final PrivateKey mlDsa65;
  private final AtomicFile image;
  private final AtomicFile mark;
  private final FileLease lease;
  private boolean first;

  /// Lock one voter's disk. Leave the lock and enrollment mark in place across restarts.
  ///
  /// @param directory existing directory for this identity
  /// @param key trusted public keys from the roster
  /// @param ed25519 matching Ed25519 signing key from the host's key store
  /// @param mlDsa65 matching ML-DSA-65 signing key from the host's key store
  /// @throws IOException if the directory or its lock is unavailable
  /// @throws GeneralSecurityException if either signing key fails the enrollment check
  public FileIdentity(Path directory, VoterKey key, PrivateKey ed25519, PrivateKey mlDsa65)
      throws IOException, GeneralSecurityException {
    super(Objects.requireNonNull(key));
    this.ed25519 = Objects.requireNonNull(ed25519);
    this.mlDsa65 = Objects.requireNonNull(mlDsa65);

    // SubjectPublicKeyInfo headers from RFC 8410 section 10.1 and RFC 9881 section 4.
    checkKey(
        KeyFactory.getInstance("Ed25519"),
        "302a300506032b6570032100" + key.ed25519(),
        Signature.getInstance("Ed25519"),
        ed25519);
    checkKey(
        KeyFactory.getInstance("ML-DSA-65"),
        "308207b2300b0609608648016503040312038207a100" + key.mlDsa65(),
        Signature.getInstance("ML-DSA-65"),
        mlDsa65);

    var home = directory.toRealPath();
    image = new AtomicFile(home.resolve("image"));
    mark = new AtomicFile(home.resolve("enrolled"));
    lease = new FileLease(home.resolve("lock"));
  }

  // Check ownership without reading private key bytes. This text can never be a voter statement.
  private static void checkKey(KeyFactory factory, String hex, Signature check, PrivateKey signer)
      throws GeneralSecurityException {
    var enrolled = factory.generatePublic(new X509EncodedKeySpec(HexFormat.of().parseHex(hex)));
    var challenge = "QuorumKit/BPCon/2/enrollment".getBytes(US_ASCII);
    var proof = signature(check, signer, challenge);

    check.initVerify(enrolled);
    check.update(challenge);
    if (!check.verify(proof)) {
      throw new InvalidKeyException("Wrong BPCon signing key");
    }
  }

  @Override
  protected synchronized Optional<byte[]> load() throws IOException {
    if (!lease.isOpen()) {
      throw new ClosedChannelException();
    }

    var saved = image.recover(Identity.MAX_IMAGE_BYTES);
    if (mark.read(0).isPresent() != saved.isPresent()) {
      throw new IOException("Incomplete BPCon disk");
    }
    first = saved.isEmpty();
    return saved;
  }

  @Override
  protected synchronized void save(byte[] next) throws IOException {
    if (first) {
      // The directory sync in replace covers this name too. A crash between the two creations
      // can leave the mark alone. The next load will stop before signing anything.
      Files.createFile(mark.path());
      first = false;
    }

    image.replace(next);
  }

  @Override
  protected byte[] sign(byte[] text) throws GeneralSecurityException {
    var first = signature(Signature.getInstance("Ed25519"), ed25519, text);
    var second = signature(Signature.getInstance("ML-DSA-65"), mlDsa65, text);
    if (first.length != 64 || second.length != 3309) {
      throw new GeneralSecurityException("Invalid BPCon signature size");
    }

    return ByteBuffer.allocate(SIGNATURE_BYTES).put(first).put(second).array();
  }

  private static byte[] signature(Signature signature, PrivateKey signer, byte[] text)
      throws GeneralSecurityException {
    signature.initSign(signer);
    signature.update(text);
    return signature.sign();
  }

  /// Release the directory lock. Close the voter first.
  ///
  /// @throws IllegalStateException if a voter is using this identity
  /// @throws IOException if releasing the lock failed
  @Override
  public synchronized void close() throws IOException {
    checkFree();
    lease.close();
  }
}
