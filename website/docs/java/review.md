---
sidebar_label: 'Java: Review a move'
description: Lose a Raft leader after a promotion. Reopen the journal and ask the new leader who votes.
---

# Why does the ledger have four voters?

The east pier has a vote. The ferry has gone dark. Alice reopens her
[maintenance ticket](./window.md) and finds the receipt for adding D.
She has no receipt for removing C.

The ledger already says Steve. Count the votes Alice would need for
another correction. Can she afford to lose one more machine?

Run four simulated peers in one JVM. Give the operator a real directory
for the plan and journal. Save `Review.java` in `api/java/` and follow
the [Java setup](./correction.md#getting-started). The second JAR
contains [MoveReview][review].

```sh
./gradlew build
java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
  -cp build/libs/quorumkit-all.jar:build/libs/quorumkit-examples.jar Review.java "$(mktemp -d)"
```

```java
import java.nio.file.Path;
import java.time.Duration;
import java.util.List;
import java.util.Map;
import java.util.Set;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.raft.Simulation;
import org.quorumkit.registry.ApprovedPlan;
import org.quorumkit.registry.MoveJournal;
import org.quorumkit.registry.MoveReview;
import org.quorumkit.registry.Placement.Host;
import org.quorumkit.registry.RaftFleet;
import org.quorumkit.registry.RaftFleet.Route;
import org.quorumkit.registry.SpareSlots;
import org.quorumkit.registry.SpareSlots.Conditions;
import org.quorumkit.registry.SpareSlots.Spare;

void main(String[] args) throws Exception {
  var file = Path.of(args[0], "plan");
  var work = Path.of(args[0], "work");
  var hosts =
      List.of(
          new Host("a", "west", 0),
          new Host("b", "north", 0),
          new Host("c", "east", 0),
          new Host("d", "east", 1));
  var ready = new Conditions(Set.of("a", "b", "c", "d"), List.of());
  var outage = new Conditions(Set.of("a", "b", "d"), List.of());
  var wait = Duration.ofSeconds(6);
  var names = StateMachine.returningNewState("Dave", Codec.utf8(), (old, name) -> name);

  try (var ledger = Simulation.group("ledger").voters("1", "2", "3").seed(42).open(names)) {
    var route = new Route("ledger", Map.of("a", "1", "b", "2", "c", "3"), ledger::awaitLeader);
    var fleet = new RaftFleet(hosts, List.of(route), ledger::nowMillis);
    var slots = new SpareSlots(fleet, List.of(new Spare("ledger", "d", "4")));
    var plan = fleet.inspect("c", wait).drain("sunday");
    var key = ApprovedPlan.save(file, 7, plan, List.of(plan.approve("ledger", "4", 1)));

    var c = ledger.peer("3");
    c.submit("Steve");
    var run = MoveJournal.start(work, ApprovedPlan.open(file, key), slots);
    run.apply(
        (slot, left) -> ledger.startLearner(slot.approval().learner()),
        () -> {
          // Use the local list to time the outage. Only a fresh read can settle who votes.
          if (c.status().voters().contains("4")) {
            ledger.crash(c);
            return outage;
          }

          return ready;
        },
        wait);

    // Read the journal with a new controller. Keep the original ticket.
    var saved = ApprovedPlan.open(file, key);
    var fresh = new RaftFleet(hosts, List.of(route), ledger::nowMillis);
    var row = MoveReview.inspect(fresh, work, saved, wait).getFirst();
    var history = row.progress().orElseThrow();
    var view = row.current().orElseThrow();

    IO.println("Last stage: " + history.last().stage());
    IO.println("Added D at " + history.added().orElseThrow().index());
    IO.println("Voters at " + view.configurationIndex() + ": " + view.voters());
    IO.println(row.finding());
    IO.println("Name on file: " + ledger.awaitLeader().readWithQuorum());
  }
}
```

```text
Last stage: TRANSFER
Added D at 4
Voters at 4: [1, 2, 3, 4]
PROMOTED
Name on file: Steve
```

<span id="can-the-shop-still-take-orders" />

## Can Alice still correct the ledger?

Yes. A, B and D can form a majority of four. All three have to answer.
Alice asked the controller to tolerate one more failure. Losing C used up that
margin, so it stopped before asking C to hand off leadership.
`TRANSFER` tells us which step the controller entered. The journal records
that step before the call.

The simulation uses C's local status to choose when to cut power. To
find out who votes, Alice asks the new leader for a [quorum read](./membership.md).
The term has changed. The configuration index still matches the receipt
at entry 4. C still has a vote.

## What if the reply went missing?

Run again in a fresh directory. Give `run.apply` just
`Duration.ofMillis(90)`. Replace the `Added D` line with
`IO.println(history.added())` and the `Name on file` line with
`IO.println(view.oldVoters())`.

This time `inspect` reports `CHANGING`. Raft needs both
[majorities](../raft/changing-voters.md). Compare `view.oldVoters()`
with `view.voters()`. Call `ledger.advanceTime(Duration.ofSeconds(1))`
and run `inspect` again. Now it reports `REVIEW_ADD`. The journal
still ends at `ADD`.

`inspect` gives one answer per approved group, in plan order. It shares
one deadline across journal reads, leader lookup and quorum checks.

| Finding | What did Alice learn? |
| --- | --- |
| `ORIGINAL` | The original voters and configuration index still match. Check if the learner started. |
| `PROMOTED` | The four voters match the addition receipt. Keep D running. |
| `REMOVED` | The final three voters match the removal receipt. Check C's other roles. |
| `CHANGING` | The leader knows a target or both voter lists apply. Let Raft finish and read again. |
| `REVIEW_ADD`, `REVIEW_REMOVE` | The last call lacks a receipt. It may still commit. |
| `REVIEW_VOTERS` | The read disagrees with the ticket or the receipts. Check for another edit or a snapshot. |
| `REVIEW_JOURNAL`, `REVIEW_INVENTORY` | Check the ticket, files, peer assignments and zones before contacting the group. |
| `UNAVAILABLE` | Alice has no fresh answer. Check the route, quorum and time left. |

A snapshot can cover a voter entry and move the configuration index.
A new leader can still have that entry in its log. The same names can
also come back after two more edits. Check the history when the index
differs.

Stop the old controller before opening the journal. Use the ticket Alice
saved separately and the original host assignments. Each group name
must still identify the same history. Check [D's disk](./learner.md)
and the other groups before approving any further work. The review
never starts a learner or issues a voter change.

[review]: https://github.com/bringhurst/quorumkit/blob/master/api/java/examples/org/quorumkit/registry/MoveReview.java
