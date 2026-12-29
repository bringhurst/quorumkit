---
sidebar_label: 'Java: Plan a host drain'
description: Plan a Raft voter move across three groups. Replay a lost probe and a conflicting report with the same inventory.
---

# The ferry office needs three disks. Who gets the first one?

Alice has until Sunday to move [three Raft voters](./groups.md) off the
ferry. The east pier has one free disk on D. The ferry computer C sits
in the same zone. Which voter could move to D today?

| Group | Hosts | What the operator knows |
| --- | --- | --- |
| `ledger` | A, B, C | Term 7, configuration at index 19 |
| `inventory` | B, C, D | Term 8, configuration at index 4 |
| `receipts` | A, C, E | Only a local copy of the voter list |

Aim for three voters in three zones. D and C share the east zone.
A is the only host in the west and has no space left. B and E
are in the north. Try placing each group on paper first.

## Ask for maintenance

Save this as `Drain.java` in `api/java/`. Use [JDK 25](./first-order.md#open-for-business).
The [planner] reads the host list and voter lists below. You can run
it with every cable unplugged.

```sh
./gradlew examplesJar
java -cp build/libs/quorumkit-examples.jar Drain.java
```

```java
import java.time.Duration;
import java.util.List;
import java.util.Map;
import java.util.Optional;
import org.quorumkit.registry.Placement;
import org.quorumkit.registry.Placement.Group;
import org.quorumkit.registry.Placement.Host;
import org.quorumkit.registry.Placement.Report;
import org.quorumkit.registry.Placement.Version;

void main() {
  var hosts =
      List.of(
          new Host("a", "west", 0),
          new Host("b", "north", 0),
          new Host("c", "east", 1),
          new Host("d", "east", 1),
          new Host("e", "north", 1));

  // Each group maps a host name to its own voter ID.
  var ledger =
      new Group("ledger", Map.of("a", "1", "b", "2", "c", "3"), Optional.of(new Version(7, 19)));
  var stock =
      new Group("inventory", Map.of("b", "1", "c", "2", "d", "3"), Optional.of(new Version(8, 4)));
  var receipts = new Group("receipts", Map.of("a", "p", "c", "q", "e", "r"), Optional.empty());
  var planner = new Placement(hosts, List.of(ledger, stock, receipts));

  // Plan the work while C can still vote. No voter moves during this call.
  var drain = planner.drain("c");
  drain.forEach(step -> IO.println(step.explain()));

  // Replay a minute of silence, then add a report from E.
  var minute = Duration.ofMinutes(1);
  var a = new Report("a", "c", Duration.ZERO, minute);
  var b = new Report("b", "c", Duration.ofSeconds(2), minute);
  var e = new Report("e", "c", Duration.ZERO, Duration.ZERO);

  IO.println("Same moves after a minute: " + planner.repair("c", List.of(a, b)).equals(drain));
  IO.println("E heard C:");
  planner.repair("c", List.of(a, b, e)).forEach(step -> IO.println(step.explain()));
}
```

```text
inventory: wait, no spare in a third zone
ledger: add d in east, then remove c
receipts: wait, no quorum-confirmed membership
Same moves after a minute: true
E heard C:
inventory: wait, check the probe reports
ledger: wait, check the probe reports
receipts: wait, no quorum-confirmed membership
```

D already votes in `inventory`. Removing C would leave the north and
east zones. Only a free disk in a third zone would help. In `ledger`,
D can take C's place in the east. The planner tries groups in name
order and picks the first eligible host by name. It counts each free
slot once per plan. A second plan starts from the same inventory.

[Ask the leaders](./fleet.md) for a [membership read](./membership.md) in each group.
If `stable()` is true, match the voter IDs against your inventory and
save the term and configuration index in `Version`. Leave it empty for
a local view or a change in flight. Keep the original membership with
the move for `addVoterIfCurrent`. Another operator could have changed
the group and changed it back.

## What if A loses contact with C?

The second caller asks for a repair. A and B each report a minute
without a reply. B took its last reading two seconds ago. Alice
needs two different observers and ignores readings older than ten
seconds. One recent reply from E puts the repair on hold. Try making
E's report eleven seconds old. Which move comes back?

The planner sets those times. [Raft's election clock](../raft/elections.md)
keeps running. Every group still counts its own votes. A missed probe
also takes a spare out of consideration. If another voter misses a
probe, the planner defers work on that group.

## Can we unplug C now?

Leave C running. These are suggestions. A real move needs approval,
space for a new learner and a [membership change](../raft/changing-voters.md)
for each step. In `ledger`, D must catch up before it can vote.
The four-voter group needs three votes. If C goes offline, A, B and D
must all cooperate. [Check both majorities](../raft/changing-voters.md#can-we-afford-another-failure)
during each joint change.
Wait for the final voter list and check C's other jobs before touching
the power cable.

## How long does it take to plan 10,000 moves?

[Try the tests][tests] with a second spare, a fourth voter or two
requests for the last disk. The largest case gives C a voter in each
of 10,000 groups. Each group has its own name, term and configuration
index. Give D room for all 10,000.

```sh
java -cp build/libs/quorumkit-examples.jar org.quorumkit.registry.PlacementCost
```

[PlacementCost][cost] starts with those saved groups and two reports.
It times sorting the groups, checking the reports and choosing the moves.
It checks the result after each run. The first ten runs warm up the JVM.
The program prints the median of the next 31 runs in nanoseconds per
plan. Network time and the work of moving voters fall outside the timer.

[cost]: https://github.com/bringhurst/quorumkit/blob/master/api/java/examples/org/quorumkit/registry/PlacementCost.java

[planner]: https://github.com/bringhurst/quorumkit/blob/master/api/java/examples/org/quorumkit/registry/Placement.java
[tests]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/test/java/org/quorumkit/registry/PlacementTest.java
