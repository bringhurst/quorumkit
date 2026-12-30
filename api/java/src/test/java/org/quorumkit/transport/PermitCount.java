package org.quorumkit.transport;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertInstanceOf;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.file.Files;
import java.nio.file.Path;
import java.time.Duration;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.concurrent.CompletionException;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.raft.CommitPosition;
import org.quorumkit.raft.NotLeaderException;
import org.quorumkit.raft.Raft;
import org.quorumkit.raft.RequestTimeoutException;
import org.quorumkit.raft.Voters;

/// C counted seven permits. A and B issued two more. Can A elect itself with D on C's old port?
/// Only A and C can form a majority while B is away. C needs A's snapshot before it can show all
/// nine permits. See the Raft paper §§5.2, 5.4 and 7.
@NullMarked
record PermitCount(Path stores, TlsPeer a, TlsPeer b, TlsPeer c, TlsPeer d, int newPort) {
  private static final Duration WAIT = Duration.ofSeconds(5);
  private static final StateMachine<Long, Long, Long> TOTAL =
      StateMachine.returningNewState(0L, Codec.int64(), Long::sum)
          .snapshotsWith("sum/1", Codec.int64());

  record Receipts(CommitPosition seven, CommitPosition nine) {}

  private Raft peer(TlsPeer desk) {
    return Raft.group("permits")
        .localPeer(desk.name())
        .directory(stores.resolve(desk.name()))
        .transport(org.quorumkit.raft.Transport.tls(desk.keys(), WAIT));
  }

  Receipts firstShift() throws IOException, InterruptedException {
    TlsPeer.enroll(a, b, c);

    try (var first = peer(a).bootstrap("a").open(TOTAL);
        var second = peer(b).joinAsLearner().open(TOTAL)) {
      var leader = first.awaitLeadership(WAIT);
      leader.addVoter("b", WAIT);

      CommitPosition seven;
      try (var third = peer(c).joinAsLearner().open(TOTAL)) {
        var added = leader.addVoter("c", WAIT);
        assertEquals(0L, third.readAtLeast(added, WAIT));

        seven = leader.submitWithPosition(7L).position();
        assertEquals(7L, third.readAtLeast(seven, WAIT));

        third.saveSnapshot();
        assertEquals(seven.index(), third.status().snapshotIndex());
      }

      var nine = leader.submitWithPosition(2L).position();
      assertEquals(9L, second.readAtLeast(nine, WAIT));

      first.saveSnapshot();
      assertEquals(nine.index(), first.status().snapshotIndex());

      var view = leader.readMembership(WAIT);
      assertTrue(view.stable());
      assertEquals(List.of("a", "b", "c"), view.voters());

      return new Receipts(seven, nine);
    }
  }

  // Compare every file while the voter is stopped. A local read alone would miss a lost vote.
  private static Map<Path, ByteBuffer> contents(Path disk) throws IOException {
    var data = new HashMap<Path, ByteBuffer>();
    try (var files = Files.walk(disk)) {
      for (var file : files.filter(Files::isRegularFile).toList()) {
        data.put(disk.relativize(file), ByteBuffer.wrap(Files.readAllBytes(file)));
      }
    }

    return data;
  }

  private static void refused(Raft config, Path disk, String reason) throws IOException {
    var before = contents(disk);
    var error =
        assertThrows(CompletionException.class, () -> config.directory(disk).open(TOTAL).close());
    var cause = assertInstanceOf(IllegalStateException.class, error.getCause());
    assertEquals(reason, cause.getMessage());

    assertEquals(before, contents(disk));
  }

  private void checkOwnership(TlsPeer moved) throws IOException {
    var disk = stores.resolve("c");
    var foreign = Raft.group("inspections").localPeer("c");
    refused(peer(d), disk, "Replica identity does not match the store");
    refused(foreign, disk, "Replica identity does not match the store");
    refused(peer(moved).bootstrap("c"), disk, "Replica store already exists");

    var empty = Files.createDirectory(stores.resolve("empty"));
    refused(peer(moved), empty, "Missing replica store");
    try (var files = Files.list(empty)) {
      assertTrue(files.findAny().isEmpty());
    }
  }

  void reopen(Receipts receipts) throws IOException, InterruptedException {
    var moved = new TlsPeer(c.name(), c.keys(), c.certificate(), newPort);
    TlsPeer.enroll(a, b, moved, d);
    checkOwnership(moved);

    try (var learner = peer(d).joinAsLearner().open(TOTAL)) {
      assertTrue(learner.status().voters().isEmpty());
      assertThrows(NotLeaderException.class, learner::requireLeadership);

      try (var alone = peer(a).open(TOTAL)) {
        assertThrows(
            RequestTimeoutException.class, () -> alone.awaitLeadership(Duration.ofMillis(1500)));
      }

      catchUp(moved, receipts);
      assertEquals(0L, learner.readLocal());
      assertTrue(learner.status().voters().isEmpty());
    }
  }

  private void catchUp(TlsPeer moved, Receipts receipts) throws InterruptedException {
    // Read C before A can send its newer snapshot. B stays offline.
    try (var third = peer(moved).open(TOTAL)) {
      assertEquals(7L, third.readLocal());
      assertEquals(receipts.seven().index(), third.status().snapshotIndex());
      assertEquals(receipts.seven().term(), third.status().term());

      try (var first = peer(a).open(TOTAL)) {
        var leader = first.awaitLeadership(WAIT);
        assertTrue(leader.term() > receipts.nine().term());
        assertEquals(9L, third.readAtLeast(receipts.nine(), WAIT));
        assertEquals(receipts.nine().index(), third.status().snapshotIndex());

        var view = leader.readMembership(WAIT);
        assertTrue(view.stable());
        assertEquals(List.of("a", "b", "c"), view.voters());
        assertEquals(receipts.nine().index(), view.configurationIndex());

        var voters = Voters.stable(view.voters());
        assertFalse(voters.canLose(Set.of("a", "d"), 0));
        assertTrue(voters.canLose(Set.of("a", "c"), 0));

        var permit = leader.submitWithPosition(1L);
        assertEquals(10L, third.readAtLeast(permit.position(), WAIT));
        assertEquals(10L, leader.readWithQuorum());
      }
    }
  }
}
