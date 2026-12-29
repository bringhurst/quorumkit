package org.quorumkit.bpcon;

import static java.nio.charset.StandardCharsets.UTF_8;
import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.fail;

import java.io.ByteArrayOutputStream;
import java.io.DataOutputStream;
import java.io.IOException;
import java.security.GeneralSecurityException;
import java.security.MessageDigest;
import java.util.Arrays;
import java.util.concurrent.Executors;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.condition.EnabledIfSystemProperty;
import org.quorumkit.bpcon.VerificationException.Reason;
import org.quorumkit.machine.Codec;
import org.quorumkit.registry.CaptionVotes;

@NullMarked
@EnabledIfSystemProperty(named = "quorumkit.bpcon", matches = "true")
class VerifierTest {
  private static final Drawing BOOK = CaptionVotes.drawing();
  private static final Verifier<String> NAMES = new Verifier<>(Codec.utf8());

  // Build the signed text without calling the native verifier. Check both the JDK's randomized
  // ML-DSA signatures and Go's deterministic signatures against the same statement.
  private static byte[] signed(Drawing drawing, int kind, long round, byte[] value, int... voters)
      throws IOException, GeneralSecurityException {
    var body = new ByteArrayOutputStream();
    try (var out = new DataOutputStream(body)) {
      var group = drawing.group().getBytes(UTF_8);
      out.write("QuorumKit/BPCon/2/voter/".getBytes(UTF_8));
      out.writeByte(kind);
      out.writeByte(group.length);
      out.write(group);
      out.writeLong(drawing.configuration());
      out.writeByte(drawing.voters().size());

      var digest = MessageDigest.getInstance("SHA3-512");
      for (var voter : drawing.voters()) {
        out.write(digest.digest(voter.bytes()));
      }

      out.writeLong(drawing.slot());
      out.writeLong(round);
      out.write(value);
    }

    var receipt = new ByteArrayOutputStream();
    receipt.write(voters.length);
    body.writeTo(receipt);
    for (int voter : voters) {
      var text = Arrays.copyOf(body.toByteArray(), body.size() + 1);
      text[body.size()] = (byte) voter;

      receipt.write(voter);
      receipt.write(CaptionVotes.sign(voter, text));
    }
    return receipt.toByteArray();
  }

  private static void reject(Reason expected, Drawing drawing, byte[] bytes) {
    var receipt = new Certificate(bytes);
    var failure = assertThrows(VerificationException.class, () -> NAMES.verify(drawing, receipt));
    assertEquals(expected, failure.reason());
  }

  @Test
  void theJdkAndGoSignTheSameBytes() throws Exception {
    var bytes = signed(BOOK, 2, 258, "Steve\0".getBytes(UTF_8), 0, 1, 3);
    var go = CaptionVotes.receipt();
    int statement = 1 + 51 + 4 + 4 * 64 + 6;
    assertArrayEquals(Arrays.copyOf(go, statement), Arrays.copyOf(bytes, statement));
    assertEquals(go.length, bytes.length);
    var receipt = new Certificate(bytes);
    Arrays.fill(bytes, (byte) 0);
    Arrays.fill(receipt.bytes(), (byte) 0);

    try (var workers = Executors.newVirtualThreadPerTaskExecutor()) {
      var first = workers.submit(() -> NAMES.verify(BOOK, receipt));
      var second = workers.submit(() -> NAMES.verify(BOOK, new Certificate(go)));
      var winner = first.get();
      assertEquals(BOOK, winner.drawing());
      assertEquals(258L, winner.round());
      assertEquals("Steve\0", winner.value());
      assertEquals(winner.value(), second.get().value());
    }
  }

  @Test
  void theKeysCanSignForAnotherDrawing() throws Exception {
    var card = new Drawing("card", 7, BOOK.voters(), 3);
    var other = signed(card, 2, 258, "Shirley".getBytes(UTF_8), 0, 1, 2);
    assertEquals("Shirley", NAMES.verify(card, new Certificate(other)).value());
    reject(Reason.WRONG_STATEMENT, BOOK, other);
    reject(
        Reason.WRONG_STATEMENT, new Drawing("book", 8, BOOK.voters(), 3), CaptionVotes.receipt());
    reject(
        Reason.WRONG_STATEMENT, new Drawing("book", 7, BOOK.voters(), 4), CaptionVotes.receipt());
  }

  @Test
  void countOnlyDistinctVotesInOrder() throws Exception {
    var name = "Shirley".getBytes(UTF_8);
    reject(Reason.WRONG_STATEMENT, BOOK, signed(BOOK, 1, 1, name, 0, 1, 2, 3));
    reject(Reason.BAD_SIGNERS, BOOK, signed(BOOK, 2, 1, name, 0, 1, 1));
    reject(Reason.BAD_SIGNERS, BOOK, signed(BOOK, 2, 1, name, 0, 1));
    reject(Reason.BAD_SIGNERS, BOOK, signed(BOOK, 2, 1, name, 0, 2, 1));

    var outsider = CaptionVotes.receipt();
    outsider[outsider.length - Approval.BYTES] = 4;
    reject(Reason.BAD_SIGNERS, BOOK, outsider);
    reject(Reason.MALFORMED, BOOK, new byte[] {3});
  }

  @Test
  void checkEverySignatureBeforeDecoding() throws Exception {
    var bytes = signed(BOOK, 2, 1, new byte[0], 0, 1, 2, 3);
    assertEquals("", NAMES.verify(BOOK, new Certificate(bytes)).value());

    bytes[bytes.length - Identity.SIGNATURE_BYTES] ^= 1;
    reject(Reason.BAD_SIGNATURE, BOOK, bytes);
    bytes[bytes.length - Identity.SIGNATURE_BYTES] ^= 1;
    bytes[bytes.length - 1] ^= 1;

    var receipt = new Certificate(bytes);
    var codec = Codec.<String>of(name -> fail(), value -> fail());
    var verifier = new Verifier<>(codec);
    var failure = assertThrows(VerificationException.class, () -> verifier.verify(BOOK, receipt));
    assertEquals(Reason.BAD_SIGNATURE, failure.reason());
  }

  @Test
  void rejectAChangedValueEvenWhenTheSignaturesPass() throws Exception {
    reject(Reason.INVALID_VALUE, BOOK, signed(BOOK, 2, 1, new byte[] {-1}, 0, 1, 2));
    var verifier =
        new Verifier<>(
            Codec.of(
                Codec.utf8()::encode,
                bytes -> {
                  Arrays.fill(bytes, (byte) 'x');
                  return new String(bytes, UTF_8);
                }));
    var receipt = new Certificate(CaptionVotes.receipt());
    var failure = assertThrows(VerificationException.class, () -> verifier.verify(BOOK, receipt));
    assertEquals(Reason.INVALID_VALUE, failure.reason());
  }

  @Test
  void fullCommandAndUnsignedNumbers() throws Exception {
    var drawing = new Drawing("月".repeat(85), -1, BOOK.voters(), Long.MIN_VALUE);
    var name = "s".repeat(1024);
    var receipt = new Certificate(signed(drawing, 2, -1, name.getBytes(UTF_8), 0, 2, 3));
    var decision = NAMES.verify(drawing, receipt);
    assertEquals(-1L, decision.round());
    assertEquals(name, decision.value());
  }
}
