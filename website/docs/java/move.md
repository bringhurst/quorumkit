---
sidebar_label: 'Java: Move a voter'
description: Move the order book off its leader. Follow two Raft receipts and a leadership transfer, then miss the first reply.
---

# When can C leave the order book?

C leads `orders`. Ada wants D to take its place. D starts with an
empty log. Which entry gives D a vote? Which one lets C stop?

Run the move twice on [simulated replicas](./groups.md) in one JVM.
The second run starts from scratch. This time the host finishes
starting D with one millisecond left on Ada's clock.

Save `Move.java` in `api/java/`. Follow the [Java setup](./first-order.md#open-for-business).
The second JAR contains the [move][move] and the [reservation book](./fleet.md).

```sh
./gradlew build
java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
  -cp build/libs/quorumkit-all.jar:build/libs/quorumkit-examples.jar Move.java
```

```java
import java.time.Duration;
import java.util.List;
import java.util.Map;
import java.util.Set;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.raft.Simulation;
import org.quorumkit.registry.Placement.Host;
import org.quorumkit.registry.RaftFleet;
import org.quorumkit.registry.RaftFleet.Route;
import org.quorumkit.registry.SpareSlots;
import org.quorumkit.registry.SpareSlots.Conditions;
import org.quorumkit.registry.SpareSlots.Spare;
import org.quorumkit.registry.VoterMove;

void main() throws InterruptedException {
  run("sunday");
  run("late");
}

void run(String id) throws InterruptedException {
  var hosts =
      List.of(
          new Host("a", "west", 0),
          new Host("b", "north", 0),
          new Host("c", "east", 0),
          new Host("d", "east", 1));
  var ready = new Conditions(Set.of("a", "b", "c", "d"), List.of());
  var wait = Duration.ofSeconds(5);
  var names = StateMachine.returningNewState("Moon", Codec.utf8(), (old, name) -> name);

  try (var orders = Simulation.group("orders").voters("1", "2", "3").seed(42).open(names)) {
    var route = new Route("orders", Map.of("a", "1", "b", "2", "c", "3"), orders::awaitLeader);
    var fleet = new RaftFleet(hosts, List.of(route), orders::nowMillis);
    var slots = new SpareSlots(fleet, List.of(new Spare("orders", "d", "4")));
    var plan = fleet.inspect("c", wait).drain(id);
    var move = new VoterMove(slots, plan.approve("orders", "4", 1));

    orders.awaitLeader().submit("Steve");
    var result =
        move.apply(
            (slot, left) -> {
              var d = orders.startLearner(slot.approval().learner());
              if (id.equals("late")) {
                orders.advanceTime(left.minusMillis(1));
              }

              return d;
            },
            () -> ready,
            wait);

    IO.println(id + ": " + result.outcome() + " at " + result.stage());
    result.added().ifPresent(entry -> IO.println("Added D at " + entry.index()));
    result.removed().ifPresent(entry -> IO.println("Removed C at " + entry.index()));

    orders.advanceTime(Duration.ofSeconds(1));
    var leader = orders.awaitLeader();
    var view = leader.requireLeadership().readMembership(wait);
    IO.println("Peer " + leader.localPeer() + " leads " + view.voters());
    IO.println("Last sale: " + leader.readWithQuorum());
  }
}
```

```text
sunday: DONE at CHECK_THREE
Added D at 4
Removed C at 7
Peer 4 leads [1, 2, 4]
Last sale: Steve
late: UNKNOWN at ADD
Peer 3 leads [1, 2, 3, 4]
Last sale: Steve
```

## What did D write at entry 5?

C opens its term at 1 and records Steve at 2. Adding D takes entries
3 and 4. The shop waits for D to apply [entry 4](./membership.md) and
asks C to confirm the four voters. Now C can hand leadership to D.

D writes a no-op at 5 to open its term. Its first membership read
still points to entry 4. The shop checks the latest conditions again.
D uses its new read to guard removal at entries 6 and 7. A final
quorum read confirms A, B and D.

Try seed `1`. B leads from the start. How many entries does that save?

## Who owns the fourth log after a timeout?

The host does. In the second run, Ada stops waiting after C admits the
addition. The group keeps running. One second later a read finds four
voters. The shop issued no removal.

A handoff can also finish out of sight. Suppose C stops just after
asking D to take over. D can win with A and B. Ada sees `UNKNOWN` at
`TRANSFER`. Ask the new leader which four voters it sees before
planning another change.

Keep the report with the approval. `completed()` lists the steps that
finished. `views()` and `conditions()` give the readings in order. Both
receipts stay in the report once they arrive. On interruption, check
`move.report()` and pass the interruption on. A second call on the same
move returns the saved report. Check the current leader and the
[learner's disk](./learner.md) before deciding what to do next.

Use one operator and one reservation book for the window. The report
and book live in memory. A process crash needs operator review. Leave
C's files alone. [Check all three groups](./window.md) before powering it off.

The host owns the clock and the routes. Give every group a unique
name. On a live host, use a monotonic clock and keep the approved
learner running after `apply` returns. Charge disk setup and each
probe to the time left. A slow callback can delay the return. The
shop checks the clock again before asking Raft for another change.

[move]: https://github.com/bringhurst/quorumkit/blob/master/api/java/examples/org/quorumkit/registry/VoterMove.java
