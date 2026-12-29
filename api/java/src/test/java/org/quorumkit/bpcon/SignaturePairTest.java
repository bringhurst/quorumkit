package org.quorumkit.bpcon;

import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.nio.ByteBuffer;
import java.security.GeneralSecurityException;
import java.security.KeyFactory;
import java.security.MessageDigest;
import java.security.PrivateKey;
import java.security.PublicKey;
import java.security.Signature;
import java.security.spec.X509EncodedKeySpec;
import java.util.HexFormat;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.quorumkit.registry.CaptionKeys;

@NullMarked
class SignaturePairTest {
  // Can A's vote count for C? Both signatures cover the signer's seat. Check the signatures from Go
  // and then sign the same text with the JDK. ML-DSA can use fresh randomness for each signature.
  @Test
  void eachSeatHasTwoKeys() throws GeneralSecurityException {
    var receipt = ByteBuffer.wrap(CaptionKeys.votes());
    assertEquals(3, receipt.get());
    var text = new byte[51 + 4 + 4 * 64 + 6 + 1];
    receipt.get(text, 0, text.length - 1);

    var roster = ByteBuffer.wrap(CaptionKeys.roster());
    var fingerprint = MessageDigest.getInstance("SHA3-512");
    for (int seat = 0; seat < 4; seat++) {
      var ed = new byte[32];
      var ml = new byte[1952];
      roster.get(ed).get(ml);
      fingerprint.update(ed);
      var expected = new byte[64];
      receipt.get(40 + seat * 64, expected);
      assertArrayEquals(expected, fingerprint.digest(ml));

      if (seat == 2) {
        continue;
      }

      assertEquals(seat, receipt.get());
      text[text.length - 1] = (byte) seat;
      var first = new byte[64];
      var second = new byte[3309];
      receipt.get(first).get(second);

      check(
          Signature.getInstance("Ed25519"),
          key(KeyFactory.getInstance("Ed25519"), "302a300506032b6570032100", ed),
          CaptionKeys.ed25519(seat),
          text,
          first);
      check(
          Signature.getInstance("ML-DSA-65"),
          key(
              KeyFactory.getInstance("ML-DSA-65"),
              "308207b2300b0609608648016503040312038207a100",
              ml),
          CaptionKeys.mlDsa65(seat),
          text,
          second);
    }

    assertFalse(receipt.hasRemaining());
    assertFalse(roster.hasRemaining());
  }

  private static PublicKey key(KeyFactory factory, String header, byte[] raw)
      throws GeneralSecurityException {
    // SubjectPublicKeyInfo headers from RFC 8410 and RFC 9881, section 4.
    var prefix = HexFormat.of().parseHex(header);
    var bytes = ByteBuffer.allocate(prefix.length + raw.length).put(prefix).put(raw);
    return factory.generatePublic(new X509EncodedKeySpec(bytes.array()));
  }

  private static void check(
      Signature signature, PublicKey key, PrivateKey signer, byte[] text, byte[] fromGo)
      throws GeneralSecurityException {
    signature.initSign(signer);
    signature.update(text);
    var fromJava = signature.sign();

    signature.initVerify(key);
    signature.update(text);
    assertTrue(signature.verify(fromJava));
    signature.update(text);
    assertTrue(signature.verify(fromGo));

    signature.update(text, 0, text.length - 1);
    signature.update((byte) 2);
    assertFalse(signature.verify(fromGo));
  }
}
