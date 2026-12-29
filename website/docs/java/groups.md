---
sidebar_label: 'Java: Share a network'
description: Cut power to the ferry office and count the votes left in three Raft groups on one clock.
---

# Can Alice correct the ledger while the ferry is in dry dock?

The ferry goes into dry dock on Sunday. That takes the ferry office
with it. Alice wants to know what she can do on Monday if the Registry
still lists Dave as a goose.

Three Raft groups use the computer on board. The ledger holds the
name in file 1042. Inventory counts blank forms. The printers count
receipts. Find the ferry in column C.

| Group | A | B | C | D | E |
| --- | --- | --- | --- | --- | --- |
| `ledger` | 1 | 2 | 3 | | |
| `inventory` | | 1 | 2 | 3 | |
| `receipts` | p | | q | | r |

Cross out C. The printer at the north office also needs repairs. Cross
out `p` on A. Which rows still have two votes?

[Build the Java library](./first-order.md#open-for-business) and save
this as `Groups.java` in `api/java/`. This simulation runs nine replicas
in one JVM. Each has its own log and application state.
While any one caller waits, the clock runs for all nine.

```java
import java.time.Duration;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.raft.RequestTimeoutException;
import org.quorumkit.raft.SimulatedNetwork;
import org.quorumkit.raft.Simulation;

void main() throws InterruptedException {
  var names = StateMachine.returningNewState("Dave", Codec.utf8(), (old, name) -> name);
  var total = StateMachine.returningNewState(0L, Codec.int64(), Long::sum);
  var network = new SimulatedNetwork();
  var wait = Duration.ofSeconds(3);

  try (var ledger =
          Simulation.group("ledger").voters("1", "2", "3").seed(42).openOn(network, names);
      var stock =
          Simulation.group("inventory").voters("1", "2", "3").seed(7).openOn(network, total);
      var receipts =
          Simulation.group("receipts").voters("p", "q", "r").seed(21).openOn(network, total)) {
    receipts.crash(receipts.peer("p"));

    // Pull one plug on the ferry. Each group loses a different voter.
    ledger.crash(ledger.peer("3"));
    stock.crash(stock.peer("2"));
    receipts.crash(receipts.peer("q"));

    try {
      receipts.awaitLeader(wait);
    } catch (RequestTimeoutException noPrinter) {
      IO.println("No printer after " + network.nowMillis() + " ms");
    }

    var correction = ledger.awaitLeader().submitWithPosition("Steve");
    IO.println("Corrected: " + correction.result());
    IO.println("Blank forms: " + stock.awaitLeader().submit(12L));

    // Bring the ledger back first. A receipt still needs another printer.
    var back = ledger.restart("3");
    IO.println("C caught up: " + back.readAtLeast(correction.position(), wait));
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
Corrected: Steve
Blank forms: 12
C caught up: Steve
Printed: 0
```

## Where did the three seconds go?

The other groups held elections while we waited for a printer. The
network routes a packet to a group and a peer ID. Voter `1` in `ledger`
saves the correction. Voter `1` in `inventory` counts blank forms.

On restart, `ledger` voter `3` reopens its disk and catches up to the
correction. The last line comes from `receipts`. Printing needs a [separate
operation](./checkout.md). We never asked for one.

Try restarting `stock` voter `2` in place of printer `q`. The last call
times out. For a one-way outage, `ledger.cut("1", "2")` drops requests
and replies going from `1` to `2` in `ledger`. `ledger.healNetwork()`
restores links in that group. Packets already on the wire can reach a
restarted peer. Closing the group discards its disks and pending traffic.

How would you move these voters before the ferry leaves?
[Check the spare hosts](./placement.md) one group at a time.
