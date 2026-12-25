package org.quorumkit.bpcon;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;

import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.Locale;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.quorumkit.machine.Codec;
import org.quorumkit.shop.MoonVotes;

@NullMarked
class DrawingTest {
  @Test
  void enrollmentCopiesTheRosterAndCountsEachKeyOnce() {
    var voters = new ArrayList<>(MoonVotes.drawing().voters());
    var moon = new Drawing("moon", 7, voters, 3);
    var key = voters.getFirst();
    var other = voters.getLast();
    voters.set(3, new VoterKey(key.ed25519().toUpperCase(Locale.ROOT), other.mlDsa65()));
    assertThrows(IllegalArgumentException.class, () -> new Drawing("moon", 7, voters, 3));
    voters.set(3, new VoterKey(other.ed25519(), key.mlDsa65().toUpperCase(Locale.ROOT)));
    assertThrows(IllegalArgumentException.class, () -> new Drawing("moon", 7, voters, 3));
    voters.set(3, key);
    assertThrows(IllegalArgumentException.class, () -> new Drawing("moon", 7, voters, 3));
    voters.clear();
    assertEquals(MoonVotes.drawing(), moon);
  }

  @Test
  void rejectNamesWithTheSameEncodingAndBadSizes() {
    var key = MoonVotes.drawing().voters().getFirst();
    var one = List.of(key);
    assertThrows(IllegalArgumentException.class, () -> new Drawing("\ud800", 1, one, 1));
    assertThrows(IllegalArgumentException.class, () -> new Drawing("月".repeat(86), 1, one, 1));
    assertThrows(IllegalArgumentException.class, () -> new Drawing("m", 0, one, 1));
    assertThrows(IllegalArgumentException.class, () -> new Drawing("m", 1, one, 0));
    assertThrows(IllegalArgumentException.class, () -> new Drawing("m", 1, List.of(), 1));
    assertThrows(
        IllegalArgumentException.class, () -> new Drawing("m", 1, Collections.nCopies(67, key), 1));
    assertThrows(IllegalArgumentException.class, () -> new VoterKey("x".repeat(64), key.mlDsa65()));
    assertThrows(IllegalArgumentException.class, () -> new VoterKey("ab", key.mlDsa65()));
    assertThrows(IllegalArgumentException.class, () -> new VoterKey(key.ed25519(), ""));
    assertThrows(
        IllegalArgumentException.class, () -> new VoterKey(key.ed25519(), "x".repeat(3904)));
    assertThrows(
        IllegalArgumentException.class, () -> new Certificate(new byte[Certificate.MAX_BYTES + 1]));
  }

  @Test
  void onlyAnEnabledVerifierCanIssueADecision() {
    var verifier = new Verifier<>(Codec.utf8());
    var drawing = MoonVotes.drawing();
    var receipt = new Certificate(MoonVotes.receipt());
    if (Boolean.getBoolean("quorumkit.bpcon")) {
      assertEquals("Steve\0", verifier.verify(drawing, receipt).value());
    } else {
      var failure =
          assertThrows(VerificationException.class, () -> verifier.verify(drawing, receipt));
      assertEquals(VerificationException.Reason.UNAVAILABLE, failure.reason());

      var votes = List.of(new Vote(new byte[1 + Identity.SIGNATURE_BYTES]));
      assertThrows(IllegalStateException.class, () -> Certificate.pack(votes));
    }
  }
}
