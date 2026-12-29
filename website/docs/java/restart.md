---
sidebar_label: 'Java: Reopen a store'
---

# We took one more order after the backup

At noon we saved a picture of the shop. The sign said *Steve*. At
12:01 Bo bought *Shirley*. At 12:02 we shut down for lunch.

Which name do we get when we reopen? Try it with a single voter and a
real directory. [Build the Java library](./first-order.md#open-for-business)
and save this as `Lunch.java` in `api/java/`.
Pick a fresh directory each time you run the whole program.

```java
import java.nio.file.Path;
import java.time.Duration;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.raft.Raft;

void main(String[] args) throws InterruptedException {
  var moonNames =
      StateMachine.returningNewState("Moon", Codec.utf8(), (previousName, newName) -> newName)
          .snapshotsWith(Codec.utf8());
  var dataDirectory = Path.of(args[0]);
  var peerConfig = Raft.group("moon").localPeer("a").directory(dataDirectory);
  var electionTimeout = Duration.ofSeconds(5);

  try (var replica = peerConfig.bootstrap("a").open(moonNames)) {
    var leadership = replica.awaitLeadership(electionTimeout);
    leadership.submit("Steve");
    replica.saveSnapshot();

    // Bo arrives a minute too late for the snapshot.
    leadership.submit("Shirley");
  }

  // Reopen the same store. The log still has the orders after noon.
  try (var recoveredReplica = peerConfig.open(moonNames)) {
    var leadership = recoveredReplica.awaitLeadership(electionTimeout);
    IO.println(leadership.readWithQuorum());
  }
}
```

```sh
java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
  -cp build/libs/quorumkit-all.jar Lunch.java build/lunch
```

```text
Shirley
```

The snapshot remembers *Steve*. The log still has Bo's order. The voter
restores the snapshot and applies the committed orders that follow it.
You can see the dividing line in `recoveredReplica.status().snapshotIndex()`.

## Why did we write `Codec.utf8()` twice?

The first codec packs **one order** into the log. The second packs the
**whole shop** into a snapshot. Today they're both a string. Start
keeping receipts and the second codec has a much bigger job.

Configure the snapshot codec on every peer before taking a snapshot.
A peer catching up can receive the whole image in one packet. Leave room
for it in your transport and on the heap.

## The line we left out the second time

`bootstrap("a")` creates the store. Try adding it to the second `open`.
It fails. That's a useful precaution on Monday morning when you can't
remember which directory holds Friday's sales.

Configuration calls return new descriptions. We kept `peerConfig` so we
could reopen the same group, peer and directory and recover the voters
from disk. Use a fresh group name if you start a new history. Old
receipts belong to the old history.

## Three lunch breaks

To start three voters together, give each its own peer ID and directory.
Set `.transport(peerTransport)` on each description and bootstrap all three
with `"a", "b", "c"`. A durable `open` can return while the other two
are still out to lunch. `awaitLeadership` waits for **this** voter to
win. If B wins, waiting on A won't find B.

Your [Transport](https://github.com/bringhurst/quorumkit/blob/master/api/java/src/main/java/org/quorumkit/raft/Transport.java)
registers routes by group and peer. Authenticate the sender before
handing a packet to the receiver. Return promptly and complete the reply
asynchronously. Each replica runs on one platform thread. Callers can
use virtual threads.

Already running A with a transport? Start B on an empty store with
`peerConfigB.joinAsLearner().open(moonNames)`. Once B can receive packets,
call `leadership.addVoter("b", membershipTimeout)` on A. Repeat for C.
[LiveGroupTest](https://github.com/bringhurst/quorumkit/blob/master/api/java/src/test/java/org/quorumkit/raft/LiveGroupTest.java)
runs this sequence in one JVM. A leadership handle lasts one term.
Closing B releases its directory. Removing its vote takes a separate
`leadership.removeVoter("b", membershipTimeout)`.

A change can finish after a timeout. Ask the current leader for
`readMembership(membershipTimeout)` and check the applied list before
taking the next step. [Try two changes in one term](./membership.md).

What if C comes back at a new address? [Give D the old port](./reuse-port.md)
and see which disk C needs to catch up.

While we were out to lunch, the art department finished the almanac.
They have a question about [the name on the cover](./cover.md).
