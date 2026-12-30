---
sidebar_label: 'Java: Restart a learner'
description: Take a Raft learner through a snapshot and two restarts. Check its voter list each time.
---

# Which disk belongs to D?

Alice [reserves a disk](./fleet.md) at the east pier. Before she can
move the ledger off the ferry, the new peer must catch up. Give D
number `4`. Stop it once before it gets a vote and once afterwards.

How will D know the difference?

Run four live replicas in one JVM. Each has its own log and thread.
Each call to [`bus.link`][routes] binds a group and a sender to one
replica. The bus delivers the packet to the receiver registered under
the destination in that group. All packets stay inside the JVM.

Follow the [Java setup](./correction.md#getting-started). Save this
as `Learner.java` in `api/java/`. The second JAR contains the bus and
learner disk. Give each run a fresh directory for the four logs.

```sh
./gradlew build
java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
  -cp build/libs/quorumkit-all.jar:build/libs/quorumkit-examples.jar Learner.java "$(mktemp -d)"
```

```java
import java.nio.file.Path;
import java.time.Duration;
import java.util.List;
import java.util.Map;
import java.util.Set;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.raft.Raft;
import org.quorumkit.registry.LearnerDisk;
import org.quorumkit.registry.LocalRoutes;
import org.quorumkit.registry.Placement.Host;
import org.quorumkit.registry.RaftFleet;
import org.quorumkit.registry.RaftFleet.Route;
import org.quorumkit.registry.SpareSlots;
import org.quorumkit.registry.SpareSlots.Conditions;
import org.quorumkit.registry.SpareSlots.Held;
import org.quorumkit.registry.SpareSlots.Spare;

void main(String[] args) throws Exception {
  var home = Path.of(args[0]);
  var bus = new LocalRoutes();
  var ledger = Raft.group("ledger");
  var names =
      StateMachine.returningNewState("Dave", Codec.utf8(), (old, name) -> name)
          .snapshotsWith("names/1", Codec.utf8());
  var wait = Duration.ofSeconds(8);

  var first = ledger.localPeer("1").directory(home.resolve("a")).transport(bus.link("ledger", "1"));
  var second =
      ledger.localPeer("2").directory(home.resolve("b")).transport(bus.link("ledger", "2"));
  var third = ledger.localPeer("3").directory(home.resolve("c")).transport(bus.link("ledger", "3"));

  try (var a = first.bootstrap("1").open(names);
      var b = second.joinAsLearner().open(names);
      var c = third.joinAsLearner().open(names)) {
    var leader = a.awaitLeadership(wait);
    leader.addVoter("2", wait);
    leader.addVoter("3", wait);

    // D will need Steve from the snapshot and Shirley from the log.
    leader.submit("Steve");
    a.saveSnapshot();
    var correction = leader.submitWithPosition("Shirley");

    var hosts =
        List.of(
            new Host("a", "west", 0),
            new Host("b", "north", 0),
            new Host("c", "east", 0),
            new Host("d", "east", 1));
    var route = new Route("ledger", Map.of("a", "1", "b", "2", "c", "3"), time -> a);
    var fleet = new RaftFleet(hosts, List.of(route), () -> System.nanoTime() / 1_000_000);

    var spare = new Spare("ledger", "d", "4");
    var slots = new SpareSlots(fleet, List.of(spare));
    var move = fleet.inspect("c", wait).drain("sunday").approve("ledger", "4", 1);
    var ready = new Conditions(Set.of("a", "b", "c", "d"), List.of());

    if (!(slots.reserve(move, () -> ready, wait) instanceof Held held)) {
      IO.println("Wait for the spare");
      return;
    }

    var disk = new LearnerDisk<>(spare, home.resolve("d"), bus.link("ledger", "4"), names);
    try (var d = disk.create(held)) {
      IO.println("D's voters at startup: " + d.status().voters());
    }

    try (var d = disk.reopen(move)) {
      leader.addVoterIfCurrent(move.learner(), move.original(), wait);
      IO.println("Voters after promotion: " + leader.readMembership(wait).voters());
      IO.println("D caught up: " + d.readAtLeast(correction.position(), wait));
    }

    // The same disk now holds a voter. Joining as a new learner would lose its vote.
    try (var d = disk.reopen(move)) {
      var next = leader.submitWithPosition("Glen");
      IO.println("D after restart: " + d.readAtLeast(next.position(), wait));
    }
  }
}
```

```text
D's voters at startup: []
Voters after promotion: [1, 2, 3, 4]
D caught up: Shirley
D after restart: Glen
```

## When can D vote?

Only `create` calls `joinAsLearner()`. It makes a new directory, saves
[the assignment][disk] in `owner` and starts peer `4` with an empty voter
list. Both restarts call `open` on the same store. Raft recovers the
voters from disk.

A checks Alice's [original approval](./membership.md) when it starts the
change. It sends D the snapshot with Steve and the later correction to
Shirley. Once D catches up, Raft can write the [joint and final lists](../raft/changing-voters.md).
D counts on the new side of the joint change. C still has its vote.
[Removing C](./move.md) takes a fresh read and another change.

<span id="what-if-the-shop-loses-the-disk" />

## What if D loses the disk?

Give the host a trusted parent directory on a local filesystem that can
sync files and directories. Keep the approval with the operator. The
label names the plan, group, hosts, peer IDs, term, configuration index
and failure policy. It cannot recover the log or tell you whether the
promotion committed.

Try `disk.create(held)` in place of the first `disk.reopen(move)`.
The directory already exists. Stop on a missing or damaged store, an
unfinished first start or a different owner. Keep the files for
inspection. Never create an empty replacement for the same peer.
After the exercise, close all four replicas and remove the temporary
directory if you have finished with the logs.

[disk]: https://github.com/bringhurst/quorumkit/blob/master/api/java/examples/org/quorumkit/registry/LearnerDisk.java
[routes]: https://github.com/bringhurst/quorumkit/blob/master/api/java/examples/org/quorumkit/registry/LocalRoutes.java
