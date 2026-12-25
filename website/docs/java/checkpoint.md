---
sidebar_label: Save the till
---

# Can we throw away Ada's vote?

Ada bought *Steve* in slot 1. Both cashiers have [her receipt](./retry.md).
They save the till and erase their votes for that slot. Bo buys *Shirley*
in slot 2. A third cashier opens up after lunch. Which orders should the
new cashier run? What balance will Ada see if she asks for a copy?

Save this as `SavedTill.java` in `java/`. The tests include the shop's
[Till][till]. Use the [same tools](./first-order.md#open-for-business)
as before.

```sh
./gradlew build
java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
    -cp build/libs/quorumkit-all.jar:build/classes/java/test SavedTill.java
```

```java
import java.io.IOException;
import org.quorumkit.paxos.Paxos;
import org.quorumkit.paxos.Simulation;
import org.quorumkit.shop.Till;
import org.quorumkit.shop.Till.Order;
import org.quorumkit.shop.Till.Receipt;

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
  }
}
```

```text
Restored through slot 1
Replayed Bo
Ada's receipt: $99
In the till: $98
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

## What goes on disk?

Choose `withCheckpoints` when starting a fresh group. Give every peer
the same format name and state codec. `Till.machine()` calls
`snapshotsWith` to save all the receipts with the balance. The state
can take up to 8 MiB. A full log has its own disk and packet formats.
Keep that group on its original format.

With a [step driver][replica], call `saveCheckpoint()` after applying
the orders. It closes the slots through `status().delivered()` and
returns the new cut. Finish any pending reads first. The driver drops
read tickets through the cut. A new read needs a new marker.

`Store.file(path)` publishes the checkpoint, promise and later votes
as one [generation](../paxos/power.md#whats-in-one-generation). Call
`club.reopen` with the same store and machine after a crash. `readLocal()`
now starts at the checkpoint. Prepare a fresh ballot to recover the
suffix. A missing page can stall takeover. `retry()` asks for it again.
Call `prepare()` for a new quorum if the source goes away.

[till]: https://github.com/bringhurst/quorumkit/blob/master/java/examples/org/quorumkit/shop/Till.java
[replica]: https://github.com/bringhurst/quorumkit/blob/master/java/src/main/java/org/quorumkit/paxos/Replica.java
