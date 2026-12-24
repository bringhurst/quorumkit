---
sidebar_label: Reopen a store
---

# We took one more order after the backup

At noon we saved a picture of the shop. The sign said *Steve*. At
12:01 Bo bought *Shirley*. At 12:02 we shut down for lunch.

Which name do we get when we reopen? Try it with a single voter and a
real directory. Save this as `Lunch.java` and run
[`moon Lunch.java build/lunch`](./first-order.md#open-for-business) from `java/`.
Pick a fresh directory each time you run the whole program.

```java
import java.nio.file.Path;
import java.time.Duration;
import org.quorumkit.Codec;
import org.quorumkit.Raft;
import org.quorumkit.StateMachine;

void main(String[] args) throws InterruptedException {
  var shop =
      StateMachine.of("Moon", Codec.utf8(), (before, name) -> name).snapshotsWith(Codec.utf8());
  var local = Raft.group("moon").localPeer("a").directory(Path.of(args[0]));
  var wait = Duration.ofSeconds(5);

  try (var moon = local.bootstrap("a").open(shop)) {
    var leader = moon.awaitLeadership(wait);
    leader.submit("Steve");
    moon.snapshot();
    leader.submit("Shirley");
  }

  try (var moon = local.open(shop)) {
    IO.println(moon.awaitLeadership(wait).read());
  }
}
```

```text
Shirley
```

The snapshot remembers *Steve*. The log still has Bo's order. The voter
restores the snapshot and applies the committed orders that follow it.
You can see the dividing line in `moon.status().snapshotIndex()`.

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

Configuration calls return new descriptions. We kept `local` so we
could reopen the same group, peer and directory and recover the voters
from disk. Use a fresh group name if you start a new history. Old
receipts belong to the old history.

## Three lunch breaks

To start three voters together, give each its own peer ID and directory.
Set `.transport(network)` on each description and bootstrap all three
with `"a", "b", "c"`. A durable `open` can return while the other two
are still out to lunch. `awaitLeadership` waits for **this** voter to
win. If B wins, waiting on A won't find B.

Your [Transport](https://github.com/bringhurst/quorumkit/blob/master/java/src/main/java/org/quorumkit/Transport.java)
registers routes by group and peer. Authenticate the sender before
handing a packet to the receiver. Return promptly and complete the reply
asynchronously. Each replica runs on one platform thread. Callers can
use virtual threads.

Already running A with a transport? Start B with `join().open(shop)` on
an empty store. Once B can receive packets, call `leader.add("b", wait)`
on A. Repeat for C.
[LiveGroupTest](https://github.com/bringhurst/quorumkit/blob/master/java/src/test/java/org/quorumkit/LiveGroupTest.java)
runs this sequence in one JVM. A leadership handle lasts one term. If
the call times out, check the [voter list](../explanation/changing-voters.md)
before trying again. Closing B releases its directory. Removing its vote
takes a separate `leader.remove("b", wait)`.

While we were out to lunch, the art department finished the almanac.
They have a question about [the name on the cover](./cover.md).
