---
sidebar_label: 'Java: Ask the leaders'
description: Ask three Raft groups which voters they have applied. Plan a host repair with the answers and replay a late probe.
---

# Which groups can still confirm their voters?

C went dark a minute ago. A and B both tried to reach it. We have
[room on D](./placement.md) for one more voter. Which group could use it?

Give each group a way to find its leader. Ask that leader to confirm
its voters with a quorum. Try to predict the three answers from the
[map of the shop](./groups.md). A's printer is still out for repairs.

Save `Survey.java` in `api/java/`. Build with [JDK 25](./first-order.md#open-for-business).
The [fleet helper][fleet] belongs to the shop examples in the test classes.

```sh
./gradlew build
java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
  -cp build/libs/quorumkit-all.jar:build/classes/java/test Survey.java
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
import org.quorumkit.shop.Placement.Host;
import org.quorumkit.shop.Placement.Report;
import org.quorumkit.shop.RaftFleet;
import org.quorumkit.shop.RaftFleet.Route;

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
    var survey = fleet.inspect("c", Duration.ofSeconds(6));

    var minute = Duration.ofMinutes(1);
    var a = new Report("a", "c", Duration.ZERO, minute);
    var b = new Report("b", "c", Duration.ZERO, minute);
    var plan = survey.repair("lunch", List.of(a, b));
    plan.explain().forEach(IO::println);

    var ordersAtLunch = plan.forGroup("orders").membership().orElseThrow();
    IO.println("Voters at lunch: " + ordersAtLunch.voters());

    // Suppose D catches up as voter 4. C is still offline.
    var four = List.of("1", "2", "3", "4");
    var finalList = List.of("1", "2", "4");
    var up = Set.of("1", "2", "4");
    var adding = Voters.joint(ordersAtLunch.voters(), four);
    var removing = Voters.joint(four, finalList);

    IO.println("Can we lose one more voter?");
    IO.println("Adding D: " + adding.canLose(up, 1));
    IO.println("Removing C: " + removing.canLose(up, 1));
    IO.println("Afterwards: " + Voters.stable(finalList).canLose(up, 1));
    IO.println("Sold: " + orders.awaitLeader().submit("Steve"));

    var e = new Report("e", "c", Duration.ZERO, Duration.ZERO);
    var replay = survey.repair("heard-c", List.of(a, b, e));
    IO.println(replay.forGroup("orders").advice().explain());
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
Sold: Steve
orders: wait, check the probe reports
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
repair. To plan maintenance on a healthy C, try `survey.drain("sunday")`.
Both calls work from the same readings without sending a packet.

Keep the plan ID, reports and original membership with any move you
approve. Check the hosts and the latest reports again before acting.
The leader checks the saved list when it [starts the change](./membership.md).
The survey starts no learners and changes no voters. A and B can still
sell Steve.

[fleet]: https://github.com/bringhurst/quorumkit/blob/master/api/java/examples/org/quorumkit/shop/RaftFleet.java
[voters]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/main/java/org/quorumkit/raft/Voters.java
