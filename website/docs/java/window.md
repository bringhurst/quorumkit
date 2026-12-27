---
sidebar_label: 'Java: Drain a host'
description: Move three Raft voters off one host. Cut the links in one group and check the other two receipts.
---

# Can Ada switch off C now?

C needs a new fan. It has a vote in [three Raft groups](./groups.md).
Ada has two free disks on D and one on F. She checks the plan and
approves all three moves. Then `inventory` loses contact with two voters.
Which disks will she use?

Run the three groups in one JVM on a shared virtual clock. Save
`Window.java` in `api/java/` and follow the [Java setup](./first-order.md#open-for-business).
The shop builds [FleetRun][run] with the other examples in the test classes.

```sh
./gradlew build
java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
  -cp build/libs/quorumkit-all.jar:build/classes/java/test Window.java
```

```java
import java.time.Duration;
import java.util.List;
import java.util.Map;
import java.util.Set;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.raft.SimulatedNetwork;
import org.quorumkit.raft.Simulation;
import org.quorumkit.shop.FleetRun;
import org.quorumkit.shop.Placement.Host;
import org.quorumkit.shop.RaftFleet;
import org.quorumkit.shop.RaftFleet.Route;
import org.quorumkit.shop.SpareSlots;
import org.quorumkit.shop.SpareSlots.Conditions;
import org.quorumkit.shop.SpareSlots.Spare;

void main() throws InterruptedException {
  var network = new SimulatedNetwork();
  var names = StateMachine.returningNewState("Moon", Codec.utf8(), (old, name) -> name);
  var total = StateMachine.returningNewState(0L, Codec.int64(), Long::sum);
  var wait = Duration.ofSeconds(6);

  try (var orders =
          Simulation.group("orders").voters("1", "2", "3").seed(42).openOn(network, names);
      var stock =
          Simulation.group("inventory").voters("1", "2", "3").seed(7).openOn(network, total);
      var receipts =
          Simulation.group("receipts").voters("p", "q", "r").seed(21).openOn(network, total)) {
    var hosts =
        List.of(
            new Host("a", "west", 0),
            new Host("b", "north", 0),
            new Host("c", "east", 0),
            new Host("d", "east", 2),
            new Host("e", "north", 0),
            new Host("f", "west", 1));
    var routes =
        List.of(
            new Route("orders", Map.of("a", "1", "b", "2", "c", "3"), orders::awaitLeader),
            new Route("inventory", Map.of("b", "1", "c", "2", "d", "3"), stock::awaitLeader),
            new Route("receipts", Map.of("a", "p", "c", "q", "e", "r"), receipts::awaitLeader));
    var fleet = new RaftFleet(hosts, routes, network::nowMillis);
    var spares =
        List.of(
            new Spare("orders", "d", "4"),
            new Spare("inventory", "f", "4"),
            new Spare("receipts", "d", "s"));
    var slots = new SpareSlots(fleet, spares);

    var plan = fleet.inspect("c", wait).drain("sunday");
    plan.explain().forEach(IO::println);

    var approved =
        List.of(
            plan.approve("inventory", "4", 1),
            plan.approve("orders", "4", 1),
            plan.approve("receipts", "s", 1));
    var run = new FleetRun(slots, plan, approved);
    var ready = new Conditions(Set.of("a", "b", "c", "d", "e", "f"), List.of());

    orders.awaitLeader().submit("Steve");
    receipts.awaitLeader().submit(1L);
    stock.isolate("1");
    stock.isolate("3");

    var report =
        run.apply(
            (slot, left) -> {
              var move = slot.approval();
              return switch (move.group()) {
                case "inventory" -> stock.startLearner(move.learner());
                case "orders" -> orders.startLearner(move.learner());
                case "receipts" -> receipts.startLearner(move.learner());
                default -> throw new IllegalArgumentException(move.group());
              };
            },
            () -> ready,
            wait);
    report.explain().forEach(IO::println);

    var sale = report.forGroup("orders").attempt().orElseThrow().removed().orElseThrow();
    var print = report.forGroup("receipts").attempt().orElseThrow().removed().orElseThrow();
    IO.println("Last sale on D: " + orders.peer("4").readAtLeast(sale, wait));
    IO.println("Print count on D: " + receipts.peer("s").readAtLeast(print, wait));

    stock.healNetwork();
    var view = stock.awaitLeader().requireLeadership().readMembership(wait);
    IO.println("Inventory voters: " + view.voters());
  }
}
```

```text
inventory: add f in west, then remove c
orders: add d in east, then remove c
receipts: add d in east, then remove c
inventory: TIMED_OUT at RESERVE
orders: DONE at CHECK_THREE
receipts: DONE at CHECK_THREE
Last sale on D: Steve
Print count on D: 1
Inventory voters: [1, 2, 3]
```

## Why is F still empty?

Ada marked all six hosts available. Only the links inside `inventory`
fail. Its voters get two seconds to confirm their list.
Nobody can reach a majority, so the [reservation book](./fleet.md)
leaves F free. The other two groups split the time left. Each runs
[its own move](./move.md) and checks both changes.

D now has two new voters. Its peer `4` can read the sale. Its peer
`s` can read the print count. Try passing `sale` to `s`. Check
`sale.group()`. Why does `readAtLeast` refuse the receipt?

## What still runs on C?

Peer `2` in `inventory` still has a vote. Leave C on. Update the host
map from fresh membership reads, check disk space and plan the last
move. Leave the old stores in place until the operator checks every
role on C.

Try a fresh run with the two `isolate` calls removed. All three moves
can finish. To move just the order book, approve only `orders` and
end the program after `report.explain().forEach(IO::println)`. Which
rows say `not approved`?

Keep the report with `report.plan().id()`. Check each `attempt()`
for its readings, completed steps and receipts. If `inventory` reports
`UNKNOWN` at `ADD`, F can still gain a vote while `orders` moves.
Ask the `inventory` leader what committed. After interruption,
`run.report()` includes the groups still waiting to start. Calling
`apply` again returns the saved report.

Use one operator and one book for this window. The shop keeps both
the report and reservations in memory. A restart needs operator review.
The host owns every replica. Use a monotonic clock on a live host.
Charge disk setup and probes to the time left. A slow callback can
use up the next group's time.

[run]: https://github.com/bringhurst/quorumkit/blob/master/api/java/examples/org/quorumkit/shop/FleetRun.java
