package org.quorumkit.bpcon;

import static java.nio.charset.StandardCharsets.UTF_8;
import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertThrows;

import java.io.IOException;
import java.nio.channels.ClosedChannelException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.security.InvalidKeyException;
import java.util.Arrays;
import java.util.List;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.condition.EnabledIfSystemProperty;
import org.junit.jupiter.api.io.TempDir;
import org.quorumkit.machine.Codec;
import org.quorumkit.registry.CaptionKeys;
import org.quorumkit.registry.CaptionVotes;

@NullMarked
@EnabledIfSystemProperty(named = "quorumkit.bpcon", matches = "true")
class FileIdentityTest {
  private static final VoterKey KEY = CaptionVotes.drawing().voters().getFirst();
  private static final Drawing ONE = new Drawing("book", 7, List.of(KEY), 3);
  private static final Proposal STEVE = new Proposal(258, "Steve\0".getBytes(UTF_8));

  private static FileIdentity disk(Path directory) throws Exception {
    return new FileIdentity(directory, KEY, CaptionKeys.ed25519(0), CaptionKeys.mlDsa65(0));
  }

  private static boolean submitted(Drawing drawing, Proposal proposal) {
    return drawing.equals(ONE) && Arrays.equals(STEVE.value(), proposal.value());
  }

  @Test
  void checkBothPrivateKeysBeforeTouchingTheDisk(@TempDir Path directory) {
    assertThrows(
        InvalidKeyException.class,
        () -> new FileIdentity(directory, KEY, CaptionKeys.ed25519(1), CaptionKeys.mlDsa65(0)));
    assertThrows(
        InvalidKeyException.class,
        () -> new FileIdentity(directory, KEY, CaptionKeys.ed25519(0), CaptionKeys.mlDsa65(1)));

    assertFalse(Files.exists(directory.resolve("lock")));
    assertFalse(Files.exists(directory.resolve("enrolled")));
    assertFalse(Files.exists(directory.resolve("image")));
  }

  @Test
  void loseTheVoteAfterItReachesDisk(@TempDir Path directory) throws Exception {
    var image = directory.resolve("image");
    var first = disk(directory);
    try (first;
        var a = Voter.create(ONE, first, FileIdentityTest::submitted)) {
      assertThrows(IllegalStateException.class, first::close);
      var page = a.prepare(258);
      var approval = a.approve(STEVE, 0, List.of(page));
      a.cast(STEVE, List.of(approval));
      assertThrows(IOException.class, () -> disk(directory.resolve(".")));
    }
    assertThrows(
        ClosedChannelException.class, () -> Voter.reopen(ONE, first, FileIdentityTest::submitted));

    try (var next = disk(directory)) {
      var saved = Files.readAllBytes(image);
      assertThrows(IOException.class, () -> Voter.create(ONE, next, FileIdentityTest::submitted));
      assertThrows(
          IllegalStateException.class,
          () -> Voter.reopen(CaptionVotes.drawing(), next, FileIdentityTest::submitted));
      assertArrayEquals(saved, Files.readAllBytes(image));

      try (var a = Voter.reopen(ONE, next, FileIdentityTest::submitted)) {
        assertEquals(new Voter.Status(258, 258, 258, 1), a.status());
        assertThrows(RefusalException.class, () -> a.prepare(258));
        var page = a.prepare(259);
        var again = new Proposal(259, STEVE.value());
        var approval = a.approve(again, 258, List.of(page));
        var receipt = Certificate.pack(List.of(a.cast(again, List.of(approval))));
        var answer = new Verifier<>(Codec.utf8()).verify(ONE, receipt);
        assertEquals("Steve\0", answer.value());
        assertEquals(259, answer.round());
      }
    }
  }

  @Test
  void losingOneFileCannotCreateAFreshVoter(@TempDir Path directory) throws Exception {
    for (var name : List.of("enrolled", "image")) {
      var home = Files.createDirectory(directory.resolve(name));
      try (var identity = disk(home);
          var a = Voter.create(ONE, identity, FileIdentityTest::submitted)) {
        a.prepare(258);
      }

      var missing = home.resolve(name);
      Files.delete(missing);
      try (var identity = disk(home)) {
        assertThrows(
            IOException.class, () -> Voter.reopen(ONE, identity, FileIdentityTest::submitted));
        assertThrows(
            IOException.class, () -> Voter.create(ONE, identity, FileIdentityTest::submitted));
        assertFalse(Files.exists(missing));
      }
    }
  }

  @Test
  void refusePartialOrOversizedImages(@TempDir Path directory) throws Exception {
    var image = directory.resolve("image");
    try (var identity = disk(directory)) {
      try (var a = Voter.create(ONE, identity, FileIdentityTest::submitted)) {
        a.prepare(258);
      }

      var complete = Files.readAllBytes(image);
      Files.write(image, Arrays.copyOf(complete, complete.length - 1));
      assertThrows(
          IllegalStateException.class,
          () -> Voter.reopen(ONE, identity, FileIdentityTest::submitted));
      Files.write(image, new byte[Identity.MAX_IMAGE_BYTES + 1]);
      assertThrows(
          IOException.class, () -> Voter.reopen(ONE, identity, FileIdentityTest::submitted));
      assertThrows(
          IOException.class, () -> Voter.create(ONE, identity, FileIdentityTest::submitted));
    }
  }
}
