---
sidebar_label: 'Java: Share a network'
description: Run three Raft groups on one virtual clock. Cut power to a shared host and check which groups can still take orders.
---

# C loses power. Can we still sell Steve?

The Moon shop runs three Raft groups. Each has three voters. Look at
which voters share a machine:

| Group | A | B | C | D | E |
| --- | --- | --- | --- | --- | --- |
| `orders` | 1 | 2 | 3 | | |
| `inventory` | | 1 | 2 | 3 | |
| `receipts` | p | | q | | r |

C loses power while A's printer is in the repair shop. Cross out C's
column and the printer at `p`. Which rows still have two votes?

[Build the Java library](./first-order.md#open-for-business) and save
this as `Groups.java` in `api/java/`. This simulation runs nine replicas
in one JVM. Each has its own log and application state.
Every call that waits runs the clock for the whole shop.

```java
import java.time.Duration;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.raft.RequestTimeoutException;
import org.quorumkit.raft.SimulatedNetwork;
import org.quorumkit.raft.Simulation;

void main() throws InterruptedException {
  var names = StateMachine.returningNewState("Moon", Codec.utf8(), (old, name) -> name);
  var total = StateMachine.returningNewState(0L, Codec.int64(), Long::sum);
  var network = new SimulatedNetwork();
  var wait = Duration.ofSeconds(3);

  try (var orders =
          Simulation.group("orders").voters("1", "2", "3").seed(42).openOn(network, names);
      var stock =
          Simulation.group("inventory").voters("1", "2", "3").seed(7).openOn(network, total);
      var receipts =
          Simulation.group("receipts").voters("p", "q", "r").seed(21).openOn(network, total)) {
    receipts.crash(receipts.peer("p"));

    orders.crash(orders.peer("3"));
    stock.crash(stock.peer("2"));
    receipts.crash(receipts.peer("q"));

    try {
      receipts.awaitLeader(wait);
    } catch (RequestTimeoutException noPrinter) {
      IO.println("No printer after " + network.nowMillis() + " ms");
    }

    var sale = orders.awaitLeader().submitWithPosition("Steve");
    IO.println("Sold: " + sale.result());
    IO.println("Books on hand: " + stock.awaitLeader().submit(12L));

    var back = orders.restart("3");
    IO.println("C caught up: " + back.readAtLeast(sale.position(), wait));
    receipts.restart("q");
    IO.println("Printed: " + receipts.awaitLeader().readWithQuorum());
  }
}
```

```sh
java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
  -cp build/libs/quorumkit-all.jar Groups.java
```

```text
No printer after 3000 ms
Sold: Steve
Books on hand: 12
C caught up: Steve
Printed: 0
```

## Where did the three seconds go?

The other groups held elections while we waited for a printer. The
network routes a packet to a group and a peer ID. Voter `1` in `orders`
can vote for Steve. Voter `1` in `inventory` counts books.

On restart, `orders` voter `3` reopens its disk and catches up to the
sale. The last line comes from `receipts`. Printing needs a [separate
operation](./checkout.md). We never asked for one.

Try restarting `stock` voter `2` in place of printer `q`. The last call
times out. For a one-way outage, `orders.cut("1", "2")` drops requests
and replies going from `1` to `2` in `orders`. `orders.healNetwork()`
restores links in that group. Packets already on the wire can reach a
restarted peer. Closing the group discards its disks and pending traffic.

How would you move these voters before taking C down for maintenance?
[Check the spare hosts](./placement.md) one group at a time.
