package org.quorumkit.registry;

import java.io.IOException;
import java.io.UncheckedIOException;
import java.nio.ByteBuffer;
import java.security.GeneralSecurityException;
import java.security.KeyFactory;
import java.security.PrivateKey;
import java.security.spec.EdECPrivateKeySpec;
import java.security.spec.NamedParameterSpec;
import java.security.spec.PKCS8EncodedKeySpec;
import java.util.Arrays;
import java.util.HexFormat;
import java.util.Objects;
import org.jspecify.annotations.NullMarked;

/// Can the JDK sign for D in the Go drawing? Use the same public test seeds as fixture.go. Anyone
/// can sign with them. Never deploy them.
@NullMarked
public final class CaptionKeys {
  private CaptionKeys() {}

  private static byte[] read(String path, int size) {
    try (var input = CaptionKeys.class.getResourceAsStream(path)) {
      if (input == null) {
        throw new IOException("Missing " + path);
      }

      var bytes = input.readNBytes(size + 1);
      if (bytes.length != size) {
        throw new IOException("Wrong size for " + path);
      }
      return bytes;
    } catch (IOException failure) {
      throw new UncheckedIOException(failure);
    }
  }

  public static byte[] roster() {
    return read("/caption.keys", 4 * (32 + 1952));
  }

  public static byte[] votes() {
    return read("/caption.votes", 10440);
  }

  public static PrivateKey ed25519(int seat) throws GeneralSecurityException {
    var seed = new byte[32];
    Arrays.fill(seed, (byte) (Objects.checkIndex(seat, 4) + 1));
    var spec = new EdECPrivateKeySpec(NamedParameterSpec.ED25519, seed);
    return KeyFactory.getInstance("Ed25519").generatePrivate(spec);
  }

  public static PrivateKey mlDsa65(int seat) throws GeneralSecurityException {
    // PKCS #8 with the seed choice from RFC 9881, section 6.
    var header = HexFormat.of().parseHex("3034020100300b060960864801650304031204228020");
    var seed = new byte[32];
    Arrays.fill(seed, (byte) (Objects.checkIndex(seat, 4) + 129));
    var bytes = ByteBuffer.allocate(header.length + seed.length).put(header).put(seed);
    return KeyFactory.getInstance("ML-DSA-65")
        .generatePrivate(new PKCS8EncodedKeySpec(bytes.array()));
  }
}
