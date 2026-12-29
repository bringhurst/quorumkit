---
sidebar_label: 'Java: Save the till'
---

# Can we throw away Ada's vote?

Ada bought *Steve* in slot 1. Both cashiers have [her receipt](./retry.md).
They save the till and erase their votes for that slot. Bo buys *Shirley*
in slot 2. A third cashier opens up after lunch. Which orders should the
new cashier run? What balance will Ada see if she asks for a copy?

Save this as `SavedTill.java` in `api/java/`. The examples JAR holds the shop's
[Till][till]. Use the [same tools](./first-order.md#open-for-business)
as before.

```sh
./gradlew build
java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
    -cp build/libs/quorumkit-all.jar:build/libs/quorumkit-examples.jar SavedTill.java
```

```java
import java.io.IOException;
import org.quorumkit.paxos.Paxos;
import org.quorumkit.paxos.Simulation;
import org.quorumkit.registry.Till;
import org.quorumkit.registry.Till.Order;
import org.quorumkit.registry.Till.Receipt;

void main() throws IOException {
  var club = Paxos.majority("club", 3).withCheckpoints("till/1");
  var ada = new Order("Ada", 7, "Steve");
  var bo = new Order("Bo", 7, "Shirley");

  try (var shop = new Simulation<>(club, 42, Till.machine())) {
    shop.crash(2);
    shop.prepare(0);
    shop.drain();
    shop.submit(0, ada);
    shop.drain();
    shop.saveCheckpoint(0);
    shop.saveCheckpoint(1);

    shop.submit(0, bo);
    shop.drain();
    shop.restart(2);
    shop.prepare(2);
    shop.drain();
    IO.println("Restored through slot " + shop.status(2).cut());
    for (var sale : shop.applied(2)) {
      IO.println("Replayed " + sale.command().customer());
    }

    long retry = shop.submit(2, ada);
    shop.drain();
    var sale = shop.applied(2).getLast();
    if (sale.slot() == retry
        && sale.command().equals(ada)
        && sale.result() instanceof Receipt copy) {
      IO.println("Ada's receipt: $" + copy.balance());
    }
    IO.println("In the till: $" + shop.readLocal(2).balance());

    shop.saveCheckpoint(2);
    shop.crash(1);
    shop.restart(1);
    shop.catchUp(1, 2);
    shop.drain();
    IO.println("Back at B: $" + shop.readLocal(1).balance());
  }
}
```

```text
Restored through slot 1
Replayed Bo
Ada's receipt: $99
In the till: $98
Back at B: $98
```

## Why does Ada's receipt still say $99?

The **cut** is the last slot in a saved till. Each of the first two
cashiers offers a checkpoint through slot 1. That copy includes
Ada's number, order and original receipt. Replaying Bo's sale spends the
second dollar. The retry uses slot 3 and returns Ada's original receipt.

Try moving both calls to `saveCheckpoint` after Bo's sale. Predict the
cut and the replay lines. Now leave one cashier's copy at slot 1. The
new cashier counts its own promise and the first one that arrives.
Which copy wins?

## Can B open again without another election?

After B restarts, its saved till still shows $99. C has closed slot 3.
`shop.catchUp(1, 2)` asks C for the next gap in B's log. C offers its
till. B saves that copy with its own promise and later votes. It can now
show the $98 balance. C keeps taking orders.

Try removing `shop.saveCheckpoint(2)`. C can send B the decisions for
slots 2 and 3. Check `shop.applied(1)` to see the difference. A leader
can send up to 256 decisions at once. Ask again when there is more to
learn. A missing reply tells B nothing about the latest balance. Use a
[read barrier](./balance.md) when the customer needs a fresh answer.

## What goes on disk?

Choose `withCheckpoints` when starting a fresh group. Give every peer
the same format name and state codec. `Till.machine()` calls
`snapshotsWith` to save all the receipts with the balance. The state
can take up to 8 MiB. Choose the format when creating the group. A full
log leaves the format name empty.

With a [step driver][replica], call `saveCheckpoint()` after applying
the orders. It closes the slots through `status().delivered()` and
returns the new cut. Finish any pending reads first. The driver drops
read tickets through the cut. A new read needs a new marker.

`Journal.directory(path)` gives Java and C++ the same [files and writer lock](../paxos/power.md#which-file-should-b-trust).
A checkpoint starts a new base with the current promise and every vote
above the cut. The next vote appends one batch. After a crash, call
`club.reopen` with the same directory and machine. `readLocal()`
now starts at the checkpoint. Prepare a fresh ballot to recover the
suffix. A missing page can stall takeover. `retry()` asks for it again.
Call `prepare()` for a new quorum if the source goes away.

What if the network loses the first copy of every page? A new ballot
changes the page identity. Starting a new ballot on every timeout can
leave B asking for the first page all afternoon. The [managed cashier](./cashiers.md)
repeats a missing page request on the same ballot. If that retry also
times out, a new ballot can find another copy. [Try losing the page][timer]
once and then losing every copy in the first ballot.

## Can C use a late page if the checksum matches?

B promises C a copy through slot 1. A read marker in slot 2 leaves
the balance alone. B saves the same balance through slot 2 and restarts.
C asks for a fresh copy. Just then the last page of the first copy
arrives. Should C start taking orders?

[Follow B from Java to C++ and back][exchange]. The two copies have
identical bytes. The late page names the old ballot, generation and cut.
C waits for the page that matches its new promise.

[exchange]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/test/java/org/quorumkit/paxos/ExchangeTest.java
[timer]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/test/java/org/quorumkit/paxos/PageTimerTest.java
[till]: https://github.com/bringhurst/quorumkit/blob/master/api/java/examples/org/quorumkit/registry/Till.java
[replica]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/main/java/org/quorumkit/paxos/Replica.java
