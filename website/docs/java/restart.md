---
sidebar_label: 'Java: Reopen a store'
---

# One correction after the snapshot

At noon the National Goose Registry took a snapshot of file 1042. It
said Steve. At 12:01 Bob changed the name to Shirley. At 12:02 the
Registry shut down for lunch.

You have the noon snapshot. Which name should you see when you reopen?
Try it with one voter and a real directory. [Build the Java library](./correction.md#getting-started)
and save this as `Lunch.java` in `api/java/`. Start with Dave in the
file. Alice corrects the name to Steve just before noon.

```java
import java.nio.file.Path;
import java.time.Duration;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.raft.Raft;

void main(String[] args) throws InterruptedException {
  var names =
      StateMachine.returningNewState("Dave", Codec.utf8(), (previousName, newName) -> newName)
          .snapshotsWith("names/1", Codec.utf8());
  var dataDirectory = Path.of(args[0]);
  var peerConfig = Raft.group("registry").localPeer("a").directory(dataDirectory);
  var electionTimeout = Duration.ofSeconds(5);

  try (var replica = peerConfig.bootstrap("a").open(names)) {
    var leadership = replica.awaitLeadership(electionTimeout);
    leadership.submit("Steve");
    replica.saveSnapshot();

    // Bob arrives a minute too late for the snapshot.
    leadership.submit("Shirley");
  }

  // The file survived lunch. Bootstrap would ask for a new store.
  try (var recoveredReplica = peerConfig.open(names)) {
    var leadership = recoveredReplica.awaitLeadership(electionTimeout);
    IO.println(leadership.readWithQuorum());
  }
}
```

```sh
lunch=$(mktemp -d)
java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
  -cp build/libs/quorumkit-all.jar Lunch.java "$lunch"
```

```text
Shirley
```

The snapshot remembers Steve. The log still has Bob's edit. The voter
restores the snapshot and applies the committed entries that follow it.
You can see the dividing line in `recoveredReplica.status().snapshotIndex()`.
The log and snapshot stay in `"$lunch"` after the program exits. When
you've finished inspecting that directory, remove it with `rm -r "$lunch"`.
Use a fresh directory for each run.

## Why did we write `Codec.utf8()` twice?

The first codec packs **one edit** into the log. The second packs the
**whole file** into a snapshot. Here they're both a string. `names/1`
means the UTF-8 bytes of the current name. Give a new format a new ID
if you add saved results for retries or change how you encode a name.

Configure the snapshot codec on every peer before taking a snapshot.
A peer catching up can receive the whole image in one packet. Leave room
for it in your transport and on the heap. To set an age limit and
check space before encoding, [wake a quiet book](./snapshot-age.md).

## How long can B take to install the image?

A has saved a total of 7 and added 2 since the snapshot. B joins as a
learner. On a link that takes 350 ms to deliver the image, can B reach 9?

Java allows 300 ms for an ordinary exchange. A snapshot gets nine seconds
by default. The clock starts before A encodes the offer and runs until A
processes B's reply. At the deadline the call expires. A later reply cannot
finish another call. If B already installed the image, a retry can confirm
that position without restoring the same state twice.

Set the budget on the sending replica with
`peerConfig.snapshotTimeout(Duration.ofSeconds(4))`. Keep the returned
configuration. Give the transport at least that long per call. The whole
learner catch-up has ten seconds, including retries. At 8 MiB/s a 64 MiB
image takes eight seconds just to cross the link. Four seconds would
force a retry on every attempt.

The election timers and the caller's deadline still run. If a promotion
times out, check membership on the current leader before trying again.
[SnapshotDelayTest](https://github.com/bringhurst/quorumkit/blob/master/api/java/src/test/java/org/quorumkit/raft/SnapshotDelayTest.java)
checks B's total after the delay and again on reopen.

## The line we left out the second time

`bootstrap("a")` creates the store. Try adding it to the second `open`.
It fails. That's a useful precaution on Monday morning when you can't
remember which directory holds Friday's corrections.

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
`peerConfigB.joinAsLearner().open(names)`. Once B can receive packets,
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

While the Registry was out to lunch, Alice finished the annual report.
Bob has a question about [the name on the cover](./cover.md).
