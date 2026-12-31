package org.quorumkit.raft;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;
import static org.junit.jupiter.api.Assumptions.assumeTrue;

import java.nio.file.Files;
import java.nio.file.Path;
import java.time.Duration;
import java.util.ArrayList;
import java.util.HexFormat;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;

/// The old group saved both fees in a joint configuration. Only A has the recovery ticket. Which
/// group and position can the new voter read after an interruption?
@NullMarked
final class SeedTest {
  private static final boolean ENABLED = Boolean.getBoolean("quorumkit.backup");
  private static final String BOOK = "022907072a0209";
  private static final HexFormat HEX = HexFormat.of();
  private static final StateMachine<String, String, String> FEES =
      StateMachine.returningNewState("", Codec.utf8(), (book, entry) -> entry)
          .snapshotsWith("receipts/1", Codec.of(HEX::parseHex, HEX::formatHex));

  private static Seed request(Path root, String ticket) {
    return new Seed(
        root.resolve("restore"), "alice", 5, ticket, "fees-east", "a", 256L << 20, 1L << 20);
  }

  @Test
  void requireApproval(@TempDir Path root) {
    assertThrows(IllegalArgumentException.class, () -> request(root, "01"));
    assertThrows(IllegalArgumentException.class, () -> request(root, "zz".repeat(64)));
    var job = request(root, "00".repeat(64));
    if (ENABLED) {
      assertThrows(
          IllegalStateException.class,
          () -> job.restoreSeed(Seed.Mode.CREATE, FEES, (step, book) -> true));
    } else {
      assertThrows(
          UnsupportedOperationException.class,
          () -> job.restoreSeed(Seed.Mode.CREATE, FEES, (step, book) -> true));
    }
    assertFalse(Files.exists(job.workspace()));
  }

  @Test
  void checkBothBooks(@TempDir Path root) throws Exception {
    assumeTrue(ENABLED);
    var worker = System.getProperty("quorumkit.seed.exchange");
    if (worker == null) {
      throw new IllegalStateException("Missing recovery worker");
    }
    var process = new ProcessBuilder(worker, "--prepare", root.toString()).inheritIO().start();
    assertEquals(0, process.waitFor());
    assertFalse(Files.exists(root.resolve("site")));
    var job = request(root, HEX.formatHex(Files.readAllBytes(root.resolve("ticket"))));
    var directory = job.workspace().resolve("seed");
    assertThrows(
        IllegalStateException.class,
        () -> job.restoreSeed(Seed.Mode.CREATE, FEES, (step, book) -> false));
    assertFalse(Files.exists(job.workspace().resolve("import")));

    var checks = new ArrayList<Seed.Check>();
    assertThrows(
        IllegalArgumentException.class,
        () ->
            job.restoreSeed(
                Seed.Mode.CREATE,
                FEES,
                (step, book) -> {
                  checks.add(step);
                  assertEquals(BOOK, book);
                  if (step == Seed.Check.REOPENED) {
                    throw new IllegalArgumentException("Cannot check saved results");
                  }
                  return true;
                }));
    assertEquals(2, checks.size());
    assertEquals(Seed.Check.SOURCE, checks.getFirst());
    assertEquals(Seed.Check.REOPENED, checks.getLast());
    assertTrue(Files.isRegularFile(job.workspace().resolve("building/quorumkit/image")));
    assertFalse(Files.exists(directory));
    assertThrows(
        IllegalStateException.class,
        () -> job.restoreSeed(Seed.Mode.CREATE, FEES, (step, book) -> true));

    var receipt = job.restoreSeed(Seed.Mode.RESUME, FEES, (step, book) -> book.equals(BOOK));
    assertEquals(new CommitPosition("fees", 8, 21), receipt.source());
    assertEquals(new CommitPosition("fees-east", 2, 1), receipt.target());
    assertEquals(
        receipt, job.restoreSeed(Seed.Mode.RESUME, FEES, (step, book) -> book.equals(BOOK)));

    try (var voter =
        Raft.group(job.group()).localPeer(job.local()).directory(directory).open(FEES)) {
      assertEquals(BOOK, voter.readLocal());
      assertEquals(receipt.target(), voter.lastUpdate().orElseThrow());
      assertThrows(
          IllegalArgumentException.class,
          () -> voter.readAtLeast(receipt.source(), Duration.ofSeconds(1)));
    }
  }
}
