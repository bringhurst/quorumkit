---
sidebar_label: 'Java: Review a move'
description: Lose a Raft leader after a promotion. Reopen the journal and ask the new leader who votes.
---

# Why does the order book have four voters?

Ada wants to replace C with D. C loses power after D gets a vote.
When Ada reopens the [maintenance ticket](./window.md), she sees a
receipt for adding D. Did C leave the group?

Run four simulated peers in one JVM. Give the operator a real directory
for the plan and journal. Save `Review.java` in `api/java/` and follow
the [Java setup](./first-order.md#open-for-business). The second JAR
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
  var names = StateMachine.returningNewState("Moon", Codec.utf8(), (old, name) -> name);

  try (var orders = Simulation.group("orders").voters("1", "2", "3").seed(42).open(names)) {
    var route = new Route("orders", Map.of("a", "1", "b", "2", "c", "3"), orders::awaitLeader);
    var fleet = new RaftFleet(hosts, List.of(route), orders::nowMillis);
    var slots = new SpareSlots(fleet, List.of(new Spare("orders", "d", "4")));
    var plan = fleet.inspect("c", wait).drain("sunday");
    var key = ApprovedPlan.save(file, 7, plan, List.of(plan.approve("orders", "4", 1)));

    var c = orders.peer("3");
    c.submit("Steve");
    var run = MoveJournal.start(work, ApprovedPlan.open(file, key), slots);
    run.apply(
        (slot, left) -> orders.startLearner(slot.approval().learner()),
        () -> {
          if (c.status().voters().contains("4")) {
            orders.crash(c);
            return outage;
          }

          return ready;
        },
        wait);

    var saved = ApprovedPlan.open(file, key);
    var fresh = new RaftFleet(hosts, List.of(route), orders::nowMillis);
    var row = MoveReview.inspect(fresh, work, saved, wait).getFirst();
    var history = row.progress().orElseThrow();
    var view = row.current().orElseThrow();

    IO.println("Last stage: " + history.last().stage());
    IO.println("Added D at " + history.added().orElseThrow().index());
    IO.println("Voters at " + view.configurationIndex() + ": " + view.voters());
    IO.println(row.finding());
    IO.println("Last sale: " + orders.awaitLeader().readWithQuorum());
  }
}
```

```text
Last stage: TRANSFER
Added D at 4
Voters at 4: [1, 2, 3, 4]
PROMOTED
Last sale: Steve
```

## Can the shop still take orders?

Yes. A, B and D can form a majority of four. All three have to answer.
Ada asked the shop to tolerate one more failure. Losing C used up that
margin, so the shop stopped before asking C to hand off leadership.
`TRANSFER` tells us which step the shop entered. The journal records
that step before the call.

The simulation uses C's local status to choose when to cut power. To
find out who votes, Ada asks the new leader for a [quorum read](./membership.md).
The term has changed. The configuration index still matches the receipt
at entry 4. C still has a vote.

## What if the reply went missing?

Run again in a fresh directory. Give `run.apply` just
`Duration.ofMillis(90)`. Replace the `Added D` line with
`IO.println(history.added())` and the `Last sale` line with
`IO.println(view.oldVoters())`.

This time `inspect` reports `CHANGING`. Raft needs both
[majorities](../raft/changing-voters.md). Compare `view.oldVoters()`
with `view.voters()`. Call `orders.advanceTime(Duration.ofSeconds(1))`
and run `inspect` again. Now it reports `REVIEW_ADD`. The journal
still ends at `ADD`.

`inspect` gives one answer per approved group, in plan order. It shares
one deadline across journal reads, leader lookup and quorum checks.

| Finding | What did Ada learn? |
| --- | --- |
| `ORIGINAL` | The original voters and configuration index still match. Check if the learner started. |
| `PROMOTED` | The four voters match the addition receipt. Keep D running. |
| `REMOVED` | The final three voters match the removal receipt. Check C's other roles. |
| `CHANGING` | The leader knows a target or both voter lists apply. Let Raft finish and read again. |
| `REVIEW_ADD`, `REVIEW_REMOVE` | The last call lacks a receipt. It may still commit. |
| `REVIEW_VOTERS` | The read disagrees with the ticket or the receipts. Check for another edit or a snapshot. |
| `REVIEW_JOURNAL`, `REVIEW_INVENTORY` | Check the ticket, files, peer assignments and zones before contacting the group. |
| `UNAVAILABLE` | Ada has no fresh answer. Check the route, quorum and time left. |

A snapshot can cover a voter entry and move the configuration index.
A new leader can still have that entry in its log. The same names can
also come back after two more edits. Check the history when the index
differs.

Stop the old controller before opening the journal. Use the ticket Ada
saved separately and the original host assignments. Each group name
must still identify the same history. Check [D's disk](./learner.md)
and the other groups before approving any further work. The review
never starts a learner or issues a voter change.

[review]: https://github.com/bringhurst/quorumkit/blob/master/api/java/examples/org/quorumkit/registry/MoveReview.java
