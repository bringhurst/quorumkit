package org.quorumkit.raft;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;
import static org.quorumkit.raft.ReplicaTest.SUMS;
import static org.quorumkit.raft.ReplicaTest.WAIT;

import java.time.Duration;
import java.util.ArrayList;
import java.util.List;
import java.util.Optional;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.Timeout;

/// Alice and Bob both read the voters before lunch. Can Bob use his approval after Alice changes
/// the group and changes it back in the same term?
@NullMarked
@Timeout(20)
class MembershipTest {
  private static final Simulation.Plan PLAN =
      Simulation.group("fees").voters("a", "b", "c").seed(42);

  @Test
  void aReceiptNamesTheFinalEntryEvenAfterAnotherChange() throws InterruptedException {
    try (var group = PLAN.open(SUMS);
        var other = Simulation.group("returns").voters("a").open(SUMS)) {
      var leader = group.awaitLeader().requireLeadership();
      var original = leader.readMembership(WAIT);
      leader.submit(7L);
      var d = group.startLearner("d");

      var added = leader.addVoterIfCurrent("d", original, WAIT);
      assertEquals("fees", added.group());
      assertEquals(leader.term(), added.term());
      assertEquals(4, added.index());
      assertEquals(7L, d.readAtLeast(added, WAIT));
      assertThrows(IllegalArgumentException.class, () -> other.peer("a").readAtLeast(added, WAIT));

      var four = leader.readMembership(WAIT);
      assertEquals(added.index(), four.configurationIndex());
      var removed = leader.removeVoterIfCurrent("d", four, WAIT);
      assertEquals(6, removed.index());
      assertEquals(leader.term(), removed.term());
      assertEquals(7L, group.peer("a").readAtLeast(removed, WAIT));

      var again = leader.addVoter("d", WAIT);
      var latest = leader.readMembership(WAIT);
      assertEquals(four.voters(), latest.voters());
      assertEquals(8, again.index());
      assertEquals(again.index(), latest.configurationIndex());
      assertEquals(4, added.index());

      var last = leader.removeVoter("d", WAIT);
      assertEquals(10, last.index());
      assertEquals(last.index(), leader.readMembership(WAIT).configurationIndex());
    }
  }

  @Test
  void aLeaderCanIssueItsOwnRemovalReceipt() throws InterruptedException {
    try (var group = PLAN.open(SUMS)) {
      var first = group.awaitLeader();
      var leader = first.requireLeadership();
      var removed = leader.removeVoter(first.localPeer(), WAIT);

      assertEquals(Status.Role.FOLLOWER, first.status().role());
      assertEquals(leader.term(), removed.term());
      assertEquals(3, removed.index());
      assertEquals(removed.index(), first.status().appliedIndex());

      var next = group.awaitLeader().requireLeadership().readMembership(WAIT);
      assertTrue(next.term() > removed.term());
      assertFalse(next.voters().contains(first.localPeer()));
      assertEquals(removed.index(), next.configurationIndex());
    }
  }

  @Test
  void loseLeadershipDuringCatchUp() throws InterruptedException {
    try (var group = PLAN.open(SUMS)) {
      var first = group.awaitLeader();
      var leader = first.requireLeadership();
      var original = leader.readMembership(WAIT);

      group.isolate(first.localPeer());
      assertThrows(
          OutcomeUnknownException.class, () -> leader.addVoterIfCurrent("d", original, WAIT));
      assertFalse(first.status().leaderReady());
      assertFalse(first.status().changingVoters());

      var next = group.awaitLeader().requireLeadership();
      var current = next.readMembership(WAIT);
      assertTrue(current.term() > original.term());
      assertEquals(original.voters(), current.voters());
      assertThrows(RejectedException.class, () -> next.addVoterIfCurrent("d", original, WAIT));

      group.startLearner("d");
      var added = next.addVoterIfCurrent("d", current, WAIT);
      assertEquals(next.term(), added.term());
      assertEquals(added.index(), next.readMembership(WAIT).configurationIndex());
    }
  }

  @Test
  void stopWaitingWhenCatchUpExpires() throws InterruptedException {
    try (var group = PLAN.open(SUMS)) {
      var leader = group.awaitLeader().requireLeadership();
      var original = leader.readMembership(WAIT);
      long start = group.nowMillis();

      // D never starts. The driver cancels catch-up after ten seconds.
      assertThrows(
          OutcomeUnknownException.class,
          () -> leader.addVoterIfCurrent("d", original, Duration.ofSeconds(30)));
      assertTrue(group.nowMillis() - start >= 10_000);
      assertTrue(group.nowMillis() - start < 11_000);
      assertEquals(original, leader.readMembership(WAIT));

      group.startLearner("d");
      var accepted = leader.addVoterIfCurrent("d", original, WAIT);
      assertEquals(3, accepted.index());
    }
  }

  @Test
  void sameTermAndSameVotersAfterTwoChanges() throws InterruptedException {
    try (var group = PLAN.open(SUMS)) {
      var replica = group.awaitLeader();
      var leader = replica.requireLeadership();
      var alice = leader.readMembership(WAIT);
      var bob = leader.readMembership(WAIT);
      assertTrue(alice.stable());
      assertEquals("fees", bob.group());
      assertEquals(alice, bob);
      assertEquals(1, bob.appliedIndex());
      assertEquals(0, bob.configurationIndex());
      assertEquals(1, replica.status().lastIndex());

      group.startLearner("d");
      leader.addVoterIfCurrent("d", alice, WAIT);
      var four = leader.readMembership(WAIT);
      assertEquals(List.of("a", "b", "c", "d"), four.voters());
      assertEquals(3, four.configurationIndex());
      assertThrows(
          StaleMembershipException.class, () -> leader.removeVoterIfCurrent("a", bob, WAIT));

      leader.removeVoter("d", WAIT);
      var back = leader.readMembership(WAIT);
      assertEquals(bob.term(), back.term());
      assertEquals(bob.voters(), back.voters());
      assertEquals(5, back.configurationIndex());
      assertEquals(0, bob.configurationIndex());
      assertThrows(StaleMembershipException.class, () -> leader.addVoterIfCurrent("d", bob, WAIT));
      assertEquals(back, leader.readMembership(WAIT));

      leader.addVoterIfCurrent("d", back, WAIT);
      leader.removeVoterIfCurrent("d", leader.readMembership(WAIT), WAIT);
      assertEquals(9, leader.readMembership(WAIT).configurationIndex());
    }
  }

  @Test
  void theOtherGroupHasTheSameVotersAndTerm() throws InterruptedException {
    try (var group = PLAN.open(SUMS);
        var other = Simulation.group("permits").voters("a", "b", "c").seed(42).open(SUMS)) {
      var leader = group.awaitLeader().requireLeadership();
      var fees = leader.readMembership(WAIT);
      var permits = other.awaitLeader().requireLeadership().readMembership(WAIT);
      assertEquals(fees.voters(), permits.voters());
      assertEquals(fees.term(), permits.term());
      assertEquals(fees.configurationIndex(), permits.configurationIndex());

      group.startLearner("d");
      assertThrows(
          StaleMembershipException.class, () -> leader.addVoterIfCurrent("d", permits, WAIT));
      assertEquals(fees, leader.readMembership(WAIT));
    }
  }

  @Test
  void aTimeoutCanLeaveALearnerCatchingUp() throws InterruptedException {
    try (var group = PLAN.open(SUMS)) {
      var leader = group.awaitLeader().requireLeadership();
      var three = leader.readMembership(WAIT);
      group.startLearner("d");
      group.isolate("d");
      assertThrows(
          OutcomeUnknownException.class,
          () -> leader.addVoterIfCurrent("d", three, Duration.ofMillis(5)));

      var pending = leader.readMembership(WAIT);
      assertFalse(pending.stable());
      assertEquals(three.voters(), pending.voters());
      assertTrue(pending.oldVoters().isEmpty());
      assertEquals(List.of("a", "b", "c", "d"), pending.target().orElseThrow());
      assertThrows(RejectedException.class, () -> leader.addVoterIfCurrent("e", three, WAIT));
      assertThrows(RejectedException.class, () -> leader.addVoter("e", WAIT));
      assertThrows(RejectedException.class, () -> leader.readWithQuorum(WAIT));

      group.healNetwork();
      group.advanceTime(Duration.ofSeconds(2));
      var result = leader.readMembership(WAIT);
      assertTrue(result.stable());
      assertEquals(pending.target().orElseThrow(), result.voters());
      assertEquals(three.voters(), pending.voters());
      assertEquals(3, result.configurationIndex());
    }
  }

  @Test
  void readTheAppliedJointListWithTheFinalListAlreadyOnDisk() throws InterruptedException {
    try (var group = Simulation.group("registry").voters("a").seed(42).open(SUMS)) {
      var replica = group.awaitLeader();
      var leader = replica.requireLeadership();
      group.startLearner("b");

      // B catches up before the deadline. A will send the joint entry at the next heartbeat.
      assertThrows(
          OutcomeUnknownException.class, () -> leader.addVoter("b", Duration.ofMillis(75)));
      assertEquals(2, replica.status().configurationIndex());
      assertEquals(1, replica.status().appliedIndex());

      var joint = leader.readMembership(WAIT);
      assertEquals(3, joint.appliedIndex());
      assertEquals(2, joint.configurationIndex());
      assertEquals(List.of("a"), joint.oldVoters());
      assertEquals(List.of("a", "b"), joint.voters());
      assertEquals(joint.voters(), joint.target().orElseThrow());
      assertFalse(joint.stable());
      assertTrue(replica.status().oldVoters().isEmpty());
      assertEquals(4, replica.status().configurationIndex());

      var stable = leader.readMembership(WAIT);
      assertTrue(stable.stable());
      assertEquals(5, stable.appliedIndex());
      assertEquals(4, stable.configurationIndex());
      assertEquals(joint.voters(), stable.voters());
      assertThrows(
          StaleMembershipException.class, () -> leader.removeVoterIfCurrent("b", joint, WAIT));
    }
  }

  @Test
  void aPendingTargetCannotBecomeAnApprovalAfterCatchUpExpires() throws InterruptedException {
    try (var group = PLAN.open(SUMS)) {
      var leader = group.awaitLeader().requireLeadership();
      var before = leader.readMembership(WAIT);
      assertThrows(OutcomeUnknownException.class, () -> leader.addVoter("d", Duration.ofMillis(5)));
      var pending = leader.readMembership(WAIT);
      assertTrue(pending.target().isPresent());

      // The caller waited 5 ms. The driver gives D ten seconds to catch up.
      group.advanceTime(Duration.ofSeconds(10));
      assertEquals(before, leader.readMembership(WAIT));

      group.startLearner("d");
      assertThrows(RejectedException.class, () -> leader.addVoterIfCurrent("d", pending, WAIT));
      assertEquals(before, leader.readMembership(WAIT));
    }
  }

  @Test
  void anIsolatedLeaderCannotConfirmItsList() throws InterruptedException {
    try (var group = PLAN.open(SUMS)) {
      var first = group.awaitLeader();
      var old = first.requireLeadership();
      var approved = old.readMembership(WAIT);
      group.isolate(first.localPeer());
      assertThrows(RequestTimeoutException.class, () -> old.readMembership(Duration.ofMillis(15)));

      var next = group.awaitLeader().requireLeadership();
      var current = next.readMembership(WAIT);
      assertTrue(current.term() > approved.term());
      assertEquals(approved.voters(), current.voters());
      assertThrows(
          StaleMembershipException.class, () -> next.addVoterIfCurrent("d", approved, WAIT));
      group.healNetwork();
      group.advanceTime(Duration.ofSeconds(1));
      assertThrows(NotLeaderException.class, () -> old.readMembership(WAIT));
      assertThrows(NotLeaderException.class, () -> old.addVoterIfCurrent("d", current, WAIT));
    }
  }

  @Test
  void aSnapshotMovesTheIndex() throws InterruptedException {
    try (var group = PLAN.open(SUMS)) {
      var replica = group.awaitLeader();
      var leader = replica.requireLeadership();
      var before = leader.readMembership(WAIT);
      leader.submit(2L);
      replica.saveSnapshot();
      var after = leader.readMembership(WAIT);
      assertEquals(2, after.configurationIndex());
      assertEquals(before.voters(), after.voters());
      assertThrows(
          StaleMembershipException.class, () -> leader.addVoterIfCurrent("d", before, WAIT));

      group.startLearner("d");
      var receipt = leader.addVoterIfCurrent("d", after, WAIT);
      assertEquals(4, leader.readMembership(WAIT).configurationIndex());

      leader.submit(1L);
      replica.saveSnapshot();
      assertEquals(5, leader.readMembership(WAIT).configurationIndex());
      assertEquals(4, receipt.index());
      assertEquals(3L, replica.readAtLeast(receipt, WAIT));
    }
  }

  @Test
  void checkTheSavedVoterIdsEvenWhenTermAndIndexMatch() throws InterruptedException {
    try (var group = PLAN.open(SUMS)) {
      var leader = group.awaitLeader().requireLeadership();
      var view = leader.readMembership(WAIT);
      var wrong =
          new Membership("fees", view.term(), 1, 0, List.of("a", "c"), List.of(), Optional.empty());
      var reversed =
          new Membership(
              "fees", view.term(), 1, 0, view.voters().reversed(), List.of(), Optional.empty());

      group.startLearner("d");
      assertThrows(
          StaleMembershipException.class, () -> leader.addVoterIfCurrent("d", wrong, WAIT));
      assertEquals(view, leader.readMembership(WAIT));

      leader.submit(2L);
      leader.addVoterIfCurrent("d", reversed, WAIT);
      var result = leader.readMembership(WAIT);
      assertEquals(List.of("c", "b", "a", "d"), result.voters());
      assertEquals(4, result.configurationIndex());
    }
  }

  @Test
  void rejectDamagedObservations() {
    var voters = List.of("a");
    var repeated = List.of("a", "a");
    var none = Optional.<List<String>>empty();

    assertThrows(
        IllegalArgumentException.class,
        () -> new Membership("registry", 0, 1, 0, voters, List.of(), none));
    assertThrows(
        IllegalArgumentException.class,
        () -> new Membership("registry", 1, 3, 4, voters, List.of(), none));
    assertThrows(
        IllegalArgumentException.class,
        () -> new Membership("registry", 1, 3, 2, List.of(), voters, none));
    assertThrows(
        IllegalArgumentException.class,
        () -> new Membership("registry", 1, 3, 2, voters, repeated, none));
    assertThrows(
        IllegalArgumentException.class,
        () -> new Membership("registry", 1, 3, 2, voters, List.of(), Optional.of(repeated)));
  }

  @Test
  void keepBothListsAndTheTarget() {
    var old = new ArrayList<>(List.of("a"));
    var next = new ArrayList<>(List.of("a", "b"));
    var joint = new Membership("registry", 1, 3, 2, next, old, Optional.of(next));
    old.clear();
    next.clear();

    assertFalse(joint.stable());
    assertEquals(List.of("a"), joint.oldVoters());
    assertEquals(List.of("a", "b"), joint.voters());
    assertEquals(joint.voters(), joint.target().orElseThrow());
    assertThrows(UnsupportedOperationException.class, () -> joint.voters().clear());
    assertThrows(UnsupportedOperationException.class, () -> joint.oldVoters().clear());
    assertThrows(UnsupportedOperationException.class, () -> joint.target().orElseThrow().clear());
  }
}
