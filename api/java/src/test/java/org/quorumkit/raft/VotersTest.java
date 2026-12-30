package org.quorumkit.raft;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.util.ArrayList;
import java.util.List;
import java.util.Set;
import java.util.concurrent.Executors;
import java.util.stream.IntStream;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.Timeout;

/// The power is out at C. Which lists could still form a quorum if B went dark too?
@NullMarked
@Timeout(20)
class VotersTest {
  private static final List<String> THREE = List.of("a", "b", "c");
  private static final List<String> FOUR = List.of("a", "b", "c", "d");
  private static final List<String> FINAL = List.of("a", "b", "d");

  @Test
  void theFourVoterGroupNeedsAllThreeSurvivors() {
    var up = Set.copyOf(FINAL);
    var adding = Voters.joint(THREE, FOUR);
    var removing = Voters.joint(FOUR, FINAL);

    assertTrue(adding.canLose(up, 0));
    assertTrue(removing.canLose(up, 0));
    assertFalse(adding.canLose(up, 1));
    assertFalse(removing.canLose(up, 1));
    assertTrue(Voters.stable(FINAL).canLose(up, 1));
    assertTrue(adding.canLose(Set.copyOf(FOUR), 1));
    assertTrue(removing.canLose(Set.copyOf(FOUR), 1));
  }

  @Test
  void matchWholeNamesAcrossBothLists() {
    // Aa and BB have the same Java hash code. Only 鵝 belongs to both lists.
    var old = new ArrayList<>(List.of("Aa", "b", "鵝"));
    var next = new ArrayList<>(List.of("鵝", "BB", "d"));
    var joint = Voters.joint(old, next);
    old.clear();
    next.clear();

    assertFalse(joint.canLose(Set.of("Aa", "鵝", "unknown"), 0));
    assertFalse(joint.canLose(Set.of("BB", "鵝", "unknown"), 0));
    assertTrue(joint.canLose(Set.of("BB", "鵝", "Aa"), 0));
    assertFalse(joint.canLose(Set.of("BB", "鵝", "Aa"), 1));
    assertTrue(joint.canLose(Set.of("b", "BB", "d", "Aa"), 0));
  }

  @Test
  void tryTwoFullListsFromAVirtualThread() throws Exception {
    var first = IntStream.range(0, 512).mapToObj(Integer::toString).toList();
    var second = IntStream.range(512, 1024).mapToObj(Integer::toString).toList();
    var both = IntStream.range(0, 1024).mapToObj(Integer::toString).toList();
    var joint = Voters.joint(first, second);

    try (var workers = Executors.newVirtualThreadPerTaskExecutor()) {
      assertTrue(workers.submit(() -> joint.canLose(Set.copyOf(both), 255)).get());
      assertFalse(workers.submit(() -> joint.canLose(Set.copyOf(both), 256)).get());
    }

    assertFalse(joint.canLose(Set.copyOf(both.subList(1, 1024)), 255));
    assertFalse(joint.canLose(Set.copyOf(both.subList(0, 1023)), 255));
  }

  @Test
  void countUtf8BytesInGroupAndVoterNames() {
    var full = "é".repeat(128);
    var longName = full + "é";
    var voters = Voters.stable(List.of(full));
    assertTrue(voters.canLose(Set.of(full), 0));

    assertEquals(full, Raft.group(full).localPeer(full).peer);
    var failure = assertThrows(IllegalArgumentException.class, () -> Raft.group(longName));
    assertEquals("Group or peer name: 258 bytes, limit 256", failure.getMessage());
    assertThrows(IllegalArgumentException.class, () -> Voters.joint(List.of(longName), THREE));
    assertThrows(IllegalArgumentException.class, () -> Voters.stable(List.of("\ud800")));
  }

  @Test
  void rejectBadListsAndLossCounts() {
    var one = Voters.stable(List.of("a"));
    assertFalse(one.canLose(Set.of(), 0));
    assertTrue(one.canLose(Set.of("a"), 0));
    assertFalse(one.canLose(Set.of("a"), Integer.MAX_VALUE));
    assertThrows(IllegalArgumentException.class, () -> one.canLose(Set.of("a"), -1));

    var repeated = List.of("a", "a", "b");
    assertThrows(IllegalArgumentException.class, () -> Voters.stable(List.of()));
    assertThrows(IllegalArgumentException.class, () -> Voters.joint(List.of(), THREE));
    assertThrows(IllegalArgumentException.class, () -> Voters.joint(THREE, List.of()));
    assertThrows(IllegalArgumentException.class, () -> Voters.joint(repeated, THREE));
    assertThrows(IllegalArgumentException.class, () -> Voters.joint(THREE, repeated));
    assertThrows(IllegalArgumentException.class, () -> Voters.stable(List.of("a\0")));
    assertThrows(
        IllegalArgumentException.class,
        () -> Voters.stable(IntStream.range(0, 513).mapToObj(Integer::toString).toList()));
  }
}
