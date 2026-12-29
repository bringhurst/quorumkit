---
sidebar_label: 'Java: Ask the leaders'
description: Ask three Raft groups which voters they have applied. Plan a repair, replay a late probe and reserve a spare disk.
---

# Which groups can still confirm their voters?

C went dark a minute ago. A and B both tried to reach it. We have
[room on D](./placement.md) for one more voter. Which group could use it?

Give each group a way to find its leader. Ask that leader to confirm
its voters with a quorum. Try to predict the three answers from the
[map of the shop](./groups.md). A's printer is still out for repairs.

Save `Survey.java` in `api/java/`. Build with [JDK 25](./first-order.md#open-for-business).
The second JAR contains the [fleet planner][fleet].

```sh
./gradlew build
java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
  -cp build/libs/quorumkit-all.jar:build/libs/quorumkit-examples.jar Survey.java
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
import org.quorumkit.raft.Voters;
import org.quorumkit.registry.Placement.Host;
import org.quorumkit.registry.Placement.Report;
import org.quorumkit.registry.RaftFleet;
import org.quorumkit.registry.RaftFleet.Route;
import org.quorumkit.registry.SpareSlots;
import org.quorumkit.registry.SpareSlots.Blocked;
import org.quorumkit.registry.SpareSlots.Conditions;
import org.quorumkit.registry.SpareSlots.Held;
import org.quorumkit.registry.SpareSlots.Spare;

void main() throws InterruptedException {
  var hosts =
      List.of(
          new Host("a", "west", 0),
          new Host("b", "north", 0),
          new Host("c", "east", 1),
          new Host("d", "east", 1),
          new Host("e", "north", 1));
  var network = new SimulatedNetwork();
  var names = StateMachine.returningNewState("Moon", Codec.utf8(), (old, name) -> name);
  var total = StateMachine.returningNewState(0L, Codec.int64(), Long::sum);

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

    var routes =
        List.of(
            new Route("orders", Map.of("a", "1", "b", "2", "c", "3"), orders::awaitLeader),
            new Route("inventory", Map.of("b", "1", "c", "2", "d", "3"), stock::awaitLeader),
            new Route("receipts", Map.of("a", "p", "c", "q", "e", "r"), receipts::awaitLeader));
    var fleet = new RaftFleet(hosts, routes, network::nowMillis);
    var slots = new SpareSlots(fleet, List.of(new Spare("orders", "d", "4")));
    var wait = Duration.ofSeconds(6);
    var survey = fleet.inspect("c", wait);

    var minute = Duration.ofMinutes(1);
    var a = new Report("a", "c", Duration.ZERO, minute);
    var b = new Report("b", "c", Duration.ZERO, minute);
    var plan = survey.repair("lunch", List.of(a, b));
    plan.explain().forEach(IO::println);

    var repair = plan.approve("orders", "4", 1);
    var ordersAtLunch = repair.original();
    IO.println("Voters at lunch: " + ordersAtLunch.voters());

    // Suppose D catches up as voter 4. C is still offline.
    var four = repair.during();
    var finalList = repair.after();
    var up = Set.of("1", "2", "4");
    var adding = Voters.joint(ordersAtLunch.voters(), four);
    var removing = Voters.joint(four, finalList);

    IO.println("Can we lose one more voter?");
    IO.println("Adding D: " + adding.canLose(up, 1));
    IO.println("Removing C: " + removing.canLose(up, 1));
    IO.println("Afterwards: " + Voters.stable(finalList).canLose(up, 1));

    var outage = new Conditions(Set.of("a", "b", "d"), List.of(a, b));
    if (slots.reserve(repair, () -> outage, wait) instanceof Blocked blocked) {
      IO.println("Wait: " + blocked.reason());
    }

    var sale = orders.awaitLeader().submitWithPosition("Steve");
    IO.println("Sold: " + sale.result());

    var e = new Report("e", "c", Duration.ZERO, Duration.ZERO);
    var replay = survey.repair("heard-c", List.of(a, b, e));
    IO.println(replay.forGroup("orders").advice().explain());

    var back = orders.restart("3");
    IO.println("C caught up: " + back.readAtLeast(sale.position(), wait));
    var sunday = fleet.inspect("c", wait).drain("sunday");
    var drain = sunday.approve("orders", "4", 1);
    var ready = new Conditions(Set.of("a", "b", "c", "d"), List.of());
    if (slots.reserve(drain, () -> ready, wait) instanceof Held held) {
      IO.println("Disk on D reserved for " + held.approval().group());
    }
  }
}
```

```text
inventory: wait, no spare in a third zone
orders: add d in east, then remove c
receipts: wait, no quorum-confirmed membership
Voters at lunch: [1, 2, 3]
Can we lose one more voter?
Adding D: false
Removing C: false
Afterwards: true
Wait: not enough votes during the move
Sold: Steve
orders: wait, check the probe reports
C caught up: Steve
Disk on D reserved for orders
```

## How much time did the printers get?

`inspect` shares six seconds among the three groups in name order.
`inventory` gets two seconds to find a leader and read the voters. If it
finishes in one second, `orders` gets half of the five seconds left.
`receipts` can use the rest. All nine replicas run in one JVM. The
[network clock](./groups.md) runs the other groups during each wait.

Only `r` can answer for the printers. Its local list gives the operator
no authority to change the group. Try adding `receipts.restart("p")`
before `inspect`. Now two printers can vote. Which group gets the last
spare on D?

## What if B loses power too?

Give [Voters][voters] the peer IDs for `orders`. D runs voter `3` in
`inventory`. In `orders` that ID belongs to C. Try `4` for D.

Both joint changes include the four-voter list. It needs three votes.
With C down, losing B would leave only A and D. The final list needs
two votes. If the shop needs to survive one more failure throughout
the move, wait for C. Try adding `"3"` to `up` to check that prediction.

`canLose` calls the [same Lean rule](../raft/changing-voters.md#can-we-afford-another-failure)
as C and C++. It checks the numbers without asking for votes. D still
needs its own disk and time to catch up.

## What can we use again?

The shop owns the map from hosts to voters. Each group confirms its
own voter IDs. If the IDs differ from the map or the group is changing
voters, the operator gets a reason to wait. The survey keeps each
[applied list](./membership.md) it could read.

`repair` checks saved reports against that survey. E's reply stops the
repair. Both plans use the same readings without sending a packet.

## Who gets the disk on D?

The operator gives the shop one [reservation book][slots] for the
maintenance window. `Spare("orders", "d", "4")` lets that group use
peer `4` on D. `approve` picks one move and asks to survive one extra
failure. `reserve` asks the leader again, checks the latest observations
and tries both joint changes. Pass host names in `Conditions`. The
[approval][approval] looks up each host's voter ID in `orders`.

At lunch the shop has to wait. On Sunday C is back. Try reserving the
Sunday move twice. Both calls get the same slot. Change the plan ID
on the second call. The first reservation still holds.

This book lives in memory. Keep it open for the whole example. A
reservation starts no learner and changes no votes. The leader must
check the original list again when it [starts the change](./membership.md).
Now [give D its disk](./learner.md) and restart it twice.

[approval]: https://github.com/bringhurst/quorumkit/blob/master/api/java/examples/org/quorumkit/registry/Approval.java
[fleet]: https://github.com/bringhurst/quorumkit/blob/master/api/java/examples/org/quorumkit/registry/RaftFleet.java
[slots]: https://github.com/bringhurst/quorumkit/blob/master/api/java/examples/org/quorumkit/registry/SpareSlots.java
[voters]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/main/java/org/quorumkit/raft/Voters.java
