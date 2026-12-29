package org.quorumkit.bpcon;

import static java.nio.charset.StandardCharsets.UTF_8;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertInstanceOf;
import static org.junit.jupiter.api.Assertions.assertThrows;

import java.io.IOException;
import java.security.GeneralSecurityException;
import java.util.Arrays;
import java.util.Collections;
import java.util.List;
import java.util.Optional;
import java.util.concurrent.ExecutionException;
import java.util.concurrent.Executors;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.condition.EnabledIfSystemProperty;
import org.quorumkit.bpcon.RefusalException.Reason;
import org.quorumkit.machine.Codec;
import org.quorumkit.registry.CaptionVotes;

@NullMarked
@EnabledIfSystemProperty(named = "quorumkit.bpcon", matches = "true")
class VoterTest {
  private static final Drawing BOOK = CaptionVotes.drawing();
  private static final Drawing ONE = new Drawing("book", 7, List.of(BOOK.voters().getFirst()), 3);
  private static final Verifier<String> NAMES = new Verifier<>(Codec.utf8());
  private static final Proposal STEVE = new Proposal(258, "Steve\0".getBytes(UTF_8));

  private enum Cut {
    NONE,
    BEFORE_SAVE,
    AFTER_SAVE,
    BEFORE_SIGN,
    AFTER_SIGN
  }

  // A cut after Save and a cut before Sign leave the same disk. Can a restart tell them apart?
  private static final class Notebook extends Identity {
    private final int peer;
    private final StringBuilder events = new StringBuilder();
    private Optional<byte[]> disk = Optional.empty();
    private Cut cut = Cut.NONE;
    private Runnable reenter = () -> {};
    private boolean incomplete;

    Notebook(int peer) {
      super(BOOK.voters().get(peer));
      this.peer = peer;
    }

    @Override
    protected Optional<byte[]> load() {
      return disk;
    }

    @Override
    protected void save(byte[] image) throws IOException {
      reenter.run();
      if (cut == Cut.BEFORE_SAVE) {
        throw new IOException("Write failed");
      }

      assertEquals(peer, image[0]);
      disk = Optional.of(image.clone());
      Arrays.fill(image, (byte) 0);
      events.append('S');
      if (cut == Cut.AFTER_SAVE) {
        throw new IOException("Write outcome unknown");
      }
    }

    @Override
    protected byte[] sign(byte[] text) throws GeneralSecurityException {
      reenter.run();
      assertEquals('S', events.charAt(events.length() - 1));
      assertEquals(peer, text[text.length - 1]);
      if (cut == Cut.BEFORE_SIGN) {
        throw new GeneralSecurityException("Signer offline");
      }

      var signature = CaptionVotes.sign(peer, text);
      events.append(text[24]);
      Arrays.fill(text, (byte) 0);
      if (cut == Cut.AFTER_SIGN) {
        throw new GeneralSecurityException("Signature lost");
      }
      return incomplete ? Arrays.copyOf(signature, 64) : signature;
    }
  }

  private static boolean submitted(Drawing drawing, Proposal proposal) {
    return (drawing.equals(BOOK) || drawing.equals(ONE))
        && Arrays.equals(STEVE.value(), proposal.value());
  }

  @Test
  void missingSecondSignatureStopsTheVoterAfterTheSave() throws Exception {
    var disk = new Notebook(0);
    disk.incomplete = true;
    try (var voter = Voter.create(ONE, disk, VoterTest::submitted)) {
      assertThrows(GeneralSecurityException.class, () -> voter.prepare(258));
      assertThrows(IllegalStateException.class, voter::status);
    }

    disk.incomplete = false;
    try (var voter = Voter.reopen(ONE, disk, VoterTest::submitted)) {
      assertEquals(258, voter.status().floor());
      assertThrows(RefusalException.class, () -> voter.prepare(258));
      voter.prepare(259);
    }
  }

  @Test
  void threeVotesMatchTheGoReceipt() throws Exception {
    var disk = new Notebook(0);
    try (var a = Voter.create(BOOK, disk, VoterTest::submitted);
        var b = Voter.create(BOOK, new Notebook(1), VoterTest::submitted);
        var c = Voter.create(BOOK, new Notebook(2), VoterTest::submitted);
        var d = Voter.create(BOOK, new Notebook(3), VoterTest::submitted)) {
      var first = a.prepare(258);
      var reports = List.of(first, c.prepare(258), d.prepare(258));
      var changed = first.bytes();
      changed[changed.length - 1] ^= 1;
      var damaged = List.of(new Report(changed), reports.get(1), reports.get(2));
      var invalid = assertThrows(RefusalException.class, () -> a.approve(STEVE, 0, damaged));
      assertEquals(Reason.INVALID_EVIDENCE, invalid.reason());

      var other = new Proposal(258, "Steve".getBytes(UTF_8));
      var missing = assertThrows(RefusalException.class, () -> a.approve(other, 0, reports));
      assertEquals(Reason.NOT_PROPOSED, missing.reason());
      assertEquals("SS3", disk.events.toString());

      var approvals =
          List.of(
              a.approve(STEVE, 0, reports),
              b.approve(STEVE, 0, reports),
              c.approve(STEVE, 0, reports));
      var bad = assertThrows(RefusalException.class, () -> d.cast(other, approvals));
      assertEquals(Reason.INVALID_EVIDENCE, bad.reason());
      assertThrows(RefusalException.class, () -> d.cast(STEVE, approvals.reversed()));

      var voteA = a.cast(STEVE, approvals);
      var voteB = b.cast(STEVE, approvals);
      var voteD = d.cast(STEVE, approvals);
      assertEquals("SS3S1S2", disk.events.toString());
      var receipt = Certificate.pack(List.of(voteA, voteB, voteD));
      var expected = NAMES.verify(BOOK, new Certificate(CaptionVotes.receipt()));
      var winner = NAMES.verify(BOOK, receipt);
      assertEquals(expected.drawing(), winner.drawing());
      assertEquals(expected.round(), winner.round());
      assertEquals(expected.value(), winner.value());
      assertEquals("Steve\0", winner.value());

      var repeated = Certificate.pack(List.of(voteA, voteB, voteB));
      var failure = assertThrows(VerificationException.class, () -> NAMES.verify(BOOK, repeated));
      assertEquals(VerificationException.Reason.BAD_SIGNERS, failure.reason());

      var mixed = voteB.bytes();
      mixed[0] ^= 1;
      assertThrows(RefusalException.class, () -> Certificate.pack(List.of(voteA, new Vote(mixed))));
    }
  }

  @Test
  void recoverWithNoRepliesAfterEveryCut() throws Exception {
    for (int step = 1; step <= 3; step++) {
      for (var cut : List.of(Cut.BEFORE_SAVE, Cut.AFTER_SAVE, Cut.BEFORE_SIGN, Cut.AFTER_SIGN)) {
        restart(step, cut);
      }
    }
  }

  private static void restart(int step, Cut cut) throws Exception {
    var disk = new Notebook(0);
    try (var voter = Voter.create(ONE, disk, VoterTest::submitted)) {
      Class<? extends Exception> expected =
          switch (cut) {
            case BEFORE_SAVE, AFTER_SAVE -> IOException.class;
            case BEFORE_SIGN, AFTER_SIGN -> GeneralSecurityException.class;
            case NONE -> throw new AssertionError();
          };
      assertThrows(
          expected,
          () -> {
            disk.cut = step == 1 ? cut : Cut.NONE;
            var report = voter.prepare(258);

            disk.cut = step == 2 ? cut : Cut.NONE;
            var approval = voter.approve(STEVE, 0, List.of(report));

            disk.cut = cut;
            voter.cast(STEVE, List.of(approval));
          });
      assertThrows(IllegalStateException.class, voter::status);
      assertThrows(IllegalStateException.class, () -> voter.prepare(259));
    }

    int saved = cut == Cut.BEFORE_SAVE ? step - 1 : step;
    int signed = cut == Cut.AFTER_SIGN ? step : step - 1;
    assertEquals("SS3S1S2".substring(0, 1 + saved + signed), disk.events.toString());
    disk.cut = Cut.NONE;
    try (var voter = Voter.reopen(ONE, disk, VoterTest::submitted)) {
      var status = voter.status();
      assertEquals(saved >= 1 ? 258 : 0, status.floor());
      assertEquals(saved >= 2 ? 258 : 0, status.lastApproval());
      assertEquals(saved >= 2 ? 1 : 0, status.approvalCount());
      assertEquals(saved == 3 ? 258 : 0, status.lastVote());

      var again = new Proposal(259, STEVE.value());
      var report = voter.prepare(259);
      var approval = voter.approve(again, status.lastVote(), List.of(report));
      var vote = voter.cast(again, List.of(approval));
      var winner = NAMES.verify(ONE, Certificate.pack(List.of(vote)));
      assertEquals(259L, winner.round());
      assertEquals("Steve\0", winner.value());
    }
  }

  @Test
  void oneOwnerOneDrawingOneDisk() throws Exception {
    var disk = new Notebook(0);
    assertThrows(IOException.class, () -> Voter.reopen(ONE, disk, VoterTest::submitted));
    assertThrows(
        IllegalArgumentException.class,
        () -> Voter.create(ONE, new Notebook(1), VoterTest::submitted));
    disk.cut = Cut.AFTER_SAVE;
    assertThrows(IOException.class, () -> Voter.create(ONE, disk, VoterTest::submitted));
    disk.cut = Cut.NONE;
    assertThrows(IOException.class, () -> Voter.create(ONE, disk, VoterTest::submitted));
    assertThrows(IllegalStateException.class, () -> Voter.reopen(BOOK, disk, VoterTest::submitted));

    try (var a = Voter.reopen(ONE, disk, VoterTest::submitted);
        var workers = Executors.newVirtualThreadPerTaskExecutor()) {
      assertThrows(
          IllegalStateException.class, () -> Voter.reopen(ONE, disk, VoterTest::submitted));
      var wrongThread = workers.submit(a::status);
      var failure = assertThrows(ExecutionException.class, wrongThread::get);
      assertInstanceOf(IllegalStateException.class, failure.getCause());

      disk.reenter =
          () -> {
            assertThrows(IllegalStateException.class, a::close);
            assertThrows(IllegalStateException.class, () -> a.prepare(300));
          };

      var report = a.prepare(-1);
      assertEquals(-1L, a.status().floor());
      var stale = assertThrows(RefusalException.class, () -> a.prepare(1));
      assertEquals(Reason.NOT_ALLOWED, stale.reason());
      assertThrows(
          RefusalException.class, () -> a.approve(STEVE, 0, Collections.nCopies(2, report)));
    }

    var image = disk.disk.orElseThrow();
    disk.disk = Optional.of(Arrays.copyOf(image, image.length - 1));
    assertThrows(IllegalStateException.class, () -> Voter.reopen(ONE, disk, VoterTest::submitted));
  }

  @Test
  void aFailedOrderCheckStopsBeforeTheSave() throws Exception {
    var disk = new Notebook(0);
    try (var voter =
        Voter.create(
            ONE,
            disk,
            (drawing, proposal) -> {
              throw new IllegalStateException("Till offline");
            })) {
      var reports = List.of(voter.prepare(258));
      var failure =
          assertThrows(IllegalStateException.class, () -> voter.approve(STEVE, 0, reports));
      assertEquals("Till offline", failure.getMessage());
      assertThrows(IllegalStateException.class, voter::status);
      assertEquals("SS3", disk.events.toString());
    }

    try (var voter = Voter.reopen(ONE, disk, VoterTest::submitted)) {
      assertEquals(new Voter.Status(258, 0, 0, 0), voter.status());
    }
  }

  @Test
  void theNextReportCarriesSixteenFullNames() throws Exception {
    var disk = new Notebook(0);
    try (var voter = Voter.create(ONE, disk, (drawing, proposal) -> true)) {
      var value = new byte[1024];
      for (int ballot = 1; ballot <= 16; ballot++) {
        var pages = List.of(voter.prepare(ballot));
        value[0] = (byte) ballot;
        var proposal = new Proposal(ballot, value);
        value[0] = 0;
        voter.approve(proposal, 0, pages);
      }

      var full = voter.prepare(17);
      assertEquals(16, voter.status().approvalCount());
      assertEquals(1024 * 16 + 10 * 16 + 3373 + 121, full.bytes().length);
      var pages = List.of(full);
      var fresh = new Proposal(17, value);
      assertThrows(RefusalException.class, () -> voter.approve(fresh, 0, pages));

      value[0] = 1;
      var known = new Proposal(17, value);
      var approval = voter.approve(known, 0, pages);
      var vote = voter.cast(known, List.of(approval));
      var receipt = Certificate.pack(List.of(vote));
      assertEquals(1024, NAMES.verify(ONE, receipt).value().length());
    }
  }

  // The largest receipt no longer fits in a buffer sized for a disk and report.
  @Test
  void packAllSixtyFourSignatures() {
    var vote = new Vote(new byte[Vote.MAX_TEXT_BYTES + Identity.SIGNATURE_BYTES]);
    var receipt = Certificate.pack(Collections.nCopies(64, vote));
    assertEquals(221363, receipt.bytes().length);
    assertEquals(64, receipt.bytes()[0]);
    assertThrows(VerificationException.class, () -> NAMES.verify(BOOK, receipt));
  }

  @Test
  void checkSizesBeforeDelivery() {
    assertThrows(IllegalArgumentException.class, () -> new Proposal(0, new byte[0]));
    assertThrows(IllegalArgumentException.class, () -> new Proposal(1, new byte[1025]));
    int signatures = Identity.SIGNATURE_BYTES;
    assertThrows(
        IllegalArgumentException.class, () -> new Report(new byte[21982 + signatures + 1]));
    assertThrows(IllegalArgumentException.class, () -> new Approval(new byte[signatures]));
    assertThrows(IllegalArgumentException.class, () -> new Vote(new byte[signatures]));
    assertThrows(IllegalArgumentException.class, () -> new Vote(new byte[5427 + signatures + 1]));
    assertThrows(RefusalException.class, () -> Certificate.pack(List.of()));
    var vote = new Vote(new byte[1 + signatures]);
    assertThrows(RefusalException.class, () -> Certificate.pack(Collections.nCopies(65, vote)));
  }
}
