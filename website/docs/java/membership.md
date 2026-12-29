---
sidebar_label: 'Java: Change the voters'
description: Read the applied Raft voters and check a saved approval on the leader. Race two operators in one term.
---

# Is Bo's approval still good?

The Moon shop runs on A, B and C. Bo gets approval to add E to that
group. Over lunch Ada adds D, runs a test and takes D out again.
Bo comes back to the same three voters and the same leader.

What can the leader check to tell that Bo missed two changes?

[Build the Java library](./first-order.md#open-for-business) and save
this as `Voters.java` in `api/java/`. The simulation runs each voter
on its own log in one JVM.

```java
import java.time.Duration;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.raft.Membership;
import org.quorumkit.raft.RejectedException;
import org.quorumkit.raft.Simulation;

void show(Membership view) {
  IO.println(view.voters() + " in term " + view.term() + " at index " + view.configurationIndex());
}

void main() throws InterruptedException {
  var names =
      StateMachine.returningNewState("Moon", Codec.utf8(), (oldName, newName) -> newName)
          .snapshotsWith(Codec.utf8());
  var shop = Simulation.group("moon").voters("a", "b", "c").seed(42);
  var wait = Duration.ofSeconds(2);

  try (var group = shop.open(names)) {
    var replica = group.awaitLeader();
    var leader = replica.requireLeadership();
    var bo = leader.readMembership(wait);
    show(bo);

    var d = group.startLearner("d");
    var ada = leader.readMembership(wait);
    var added = leader.addVoterIfCurrent("d", ada, wait);
    IO.println("D through entry " + added.index() + ": " + d.readAtLeast(added, wait));

    var four = leader.readMembership(wait);
    show(four);
    if (!four.stable() || four.configurationIndex() != added.index()) {
      IO.println("Check who changed the voters");
      return;
    }

    var removed = leader.removeVoterIfCurrent("d", four, wait);
    IO.println("Removed D at entry " + removed.index());
    show(leader.readMembership(wait));

    group.startLearner("e");
    try {
      leader.addVoterIfCurrent("e", bo, wait);
    } catch (RejectedException refused) {
      IO.println("Check the plan again");
    }
  }
}
```

```sh
java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
  -cp build/libs/quorumkit-all.jar Voters.java
```

```text
[a, b, c] in term 1 at index 0
D through entry 3: Moon
[a, b, c, d] in term 1 at index 3
Removed D at entry 5
[a, b, c] in term 1 at index 5
Check the plan again
```

## What happened to index 1?

The initial list starts at zero. The leader writes a no-op at 1 when
it wins the election. Adding D takes a [joint entry](../raft/changing-voters.md)
at 2 and a final entry at 3. Removing D takes two more. The leader
checks Bo's group, term, configuration index and voter IDs as it reserves
the change. Bo's list still says zero.

Try adding `leader.submit("Steve")` just before Ada reads `four`. An
ordinary sale moves `appliedIndex()` and leaves `configurationIndex()`
alone. Now call `replica.saveSnapshot()` after the sale and try again.
A [snapshot](./restart.md) that covers the last voter list moves its
index to the snapshot position.

## Did D get a vote?

`addVoterIfCurrent` waits for D to catch up and for the leader to apply
the final list. Its [receipt] names that entry. D can still be waiting
to hear that entry 3 committed. `d.readAtLeast(added, wait)` waits for
D to apply it and returns D's local state. A later sale can show up too.

Ada reads the voters again on the same leader handle. The handle checks
the term. Ada checks for a stable list at entry 3. She passes that view
to `removeVoterIfCurrent` so the leader can check it again when removal
starts. The second receipt names entry 5.

For an immediate edit, `addVoter` and `removeVoter` start from the list
on the leader's thread and return the same kind of receipt. Keep the
original [Membership][membership] with any change that needs approval.

After `OutcomeUnknownException` or `InterruptedWriteException`, stop
issuing changes. The first call can still commit. Find the current leader
and call `readMembership` again. A local `status()` can show a newer
list on disk before it commits.

- During catch-up, `target()` shows the leader's plan for D. The current
  voters still decide. A new leader can drop the plan.
- During a joint change, `oldVoters()` and `voters()` each need a majority.
  The leader can [append a read barrier](../reference/reads.md#who-can-vote-now)
  to confirm the applied lists.
- Once `stable()` is true, compare the whole list with the one you wanted.
  If the group cannot confirm its voters, leave the next step for later.

What if C also votes in two other groups? [Plan a drain](./placement.md)
before you turn it off.

[membership]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/main/java/org/quorumkit/raft/Membership.java
[receipt]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/main/java/org/quorumkit/raft/CommitPosition.java
