package org.quorumkit.bpcon;

import static java.nio.charset.StandardCharsets.UTF_8;
import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Arrays;
import java.util.List;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.condition.EnabledIfSystemProperty;
import org.junit.jupiter.api.io.TempDir;
import org.quorumkit.bpcon.RefusalException.Reason;
import org.quorumkit.machine.Codec;
import org.quorumkit.registry.CaptionKeys;
import org.quorumkit.registry.CaptionVotes;

/// Can D approve Shirley in Java and vote for Steve in C++? Use one disk for D. Leave C offline
/// when the next ballot asks D which name won.
@NullMarked
@EnabledIfSystemProperty(named = "quorumkit.bpcon", matches = "true")
class ExchangeTest {
  private static final Drawing BOOK = CaptionVotes.drawing();
  private static final Proposal STEVE = new Proposal(258, "Steve\0".getBytes(UTF_8));
  private static final Proposal SHIRLEY = new Proposal(258, "Shirley".getBytes(UTF_8));

  private static boolean submitted(Drawing drawing, Proposal proposal) {
    var name = proposal.value();
    return drawing.equals(BOOK)
        && (Arrays.equals(STEVE.value(), name) || Arrays.equals(SHIRLEY.value(), name));
  }

  private static FileIdentity desk(Path directory, int seat) throws Exception {
    return new FileIdentity(
        directory, BOOK.voters().get(seat), CaptionKeys.ed25519(seat), CaptionKeys.mlDsa65(seat));
  }

  @Test
  void handDToCppBetweenApprovalAndVote(@TempDir Path home) throws Exception {
    var fourth = Files.createDirectory(home.resolve("D"));
    try (var first = desk(Files.createDirectory(home.resolve("A")), 0);
        var second = desk(Files.createDirectory(home.resolve("B")), 1);
        var a = Voter.create(BOOK, first, ExchangeTest::submitted);
        var b = Voter.create(BOOK, second, ExchangeTest::submitted)) {
      List<Approval> approvals;
      try (var third = desk(Files.createDirectory(home.resolve("C")), 2);
          var disk = desk(fourth, 3);
          var c = Voter.create(BOOK, third, ExchangeTest::submitted);
          var d = Voter.create(BOOK, disk, ExchangeTest::submitted)) {
        var pages = List.of(a.prepare(258), b.prepare(258), c.prepare(258));
        d.approve(SHIRLEY, 0, pages);
        approvals =
            List.of(
                a.approve(STEVE, 0, pages), b.approve(STEVE, 0, pages), c.approve(STEVE, 0, pages));

        var alias = Files.createSymbolicLink(home.resolve("alias"), fourth);
        assertThrows(IOException.class, () -> desk(alias, 3));
        exchange(home, "locked");
      }

      for (int i = 0; i < approvals.size(); i++) {
        Files.write(home.resolve("approval-" + i), approvals.get(i).bytes());
      }
      exchange(home, "vote");

      var vote = new Vote(Files.readAllBytes(home.resolve("vote")));
      var votes = List.of(a.cast(STEVE, approvals), b.cast(STEVE, approvals), vote);
      var winner = new Verifier<>(Codec.utf8()).verify(BOOK, Certificate.pack(votes));
      assertEquals(258, winner.round());
      assertEquals("Steve\0", winner.value());

      try (var disk = desk(fourth, 3);
          var d = Voter.reopen(BOOK, disk, ExchangeTest::submitted)) {
        assertEquals(new Voter.Status(258, 258, 258, 1), d.status());

        var image = fourth.resolve("image");
        var saved = Files.readAllBytes(image);
        var repeat = assertThrows(RefusalException.class, () -> d.cast(STEVE, approvals));
        assertEquals(Reason.NOT_ALLOWED, repeat.reason());
        assertArrayEquals(saved, Files.readAllBytes(image));
        exchange(home, "locked");

        // D's old approval was for Shirley. Approving Steve adds a second name.
        var pages = List.of(a.prepare(259), b.prepare(259), d.prepare(259));
        var again = new Proposal(259, STEVE.value());
        var blank = assertThrows(RefusalException.class, () -> d.approve(again, 0, pages));
        assertEquals(Reason.NOT_ALLOWED, blank.reason());

        d.approve(again, 258, pages);
        assertEquals(new Voter.Status(259, 259, 258, 2), d.status());
      }
    }
  }

  private static void exchange(Path home, String turn) throws Exception {
    var program = System.getProperty("quorumkit.bpcon.exchange");
    if (program == null) {
      throw new IllegalStateException("No C++ BPCon executable");
    }

    var process =
        new ProcessBuilder(program, turn)
            .directory(home.toFile())
            .redirectError(ProcessBuilder.Redirect.INHERIT)
            .start();

    if (turn.equals("vote")) {
      // C++ has reopened D. Try the same directory before letting it vote.
      try (var ready = process.getInputStream();
          var resume = process.getOutputStream()) {
        assertEquals('D', ready.read());
        assertThrows(IOException.class, () -> desk(home.resolve("D"), 3));
        resume.write('D');
      }
    }

    assertEquals(0, process.waitFor());
  }
}
