---
sidebar_label: 'Java: Drain a host'
description: Move three Raft voters off one host. Cut the links in one group and check the other two receipts.
---

# Can Alice switch off the ferry computer now?

It is Sunday. The dockyard wants the ferry. Alice has found a disk for
each of its [three Raft voters](./groups.md). D has two slots at the
east pier. F has one in the west.

She approves the plan. Just then `inventory` loses contact with two
voters. Mark the disks you expect to find empty when the work stops.

Run the three groups in one JVM on a shared virtual clock. Save
`Window.java` in `api/java/` and follow the [Java setup](./correction.md#getting-started).
The second JAR contains [FleetRun][run].
Give Alice a fresh directory for the plan and [move journals][journal].

```sh
./gradlew build
java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
  -cp build/libs/quorumkit-all.jar:build/libs/quorumkit-examples.jar Window.java "$(mktemp -d)"
```

```java
import java.nio.file.Path;
import java.time.Duration;
import java.util.List;
import java.util.Map;
import java.util.Set;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.raft.SimulatedNetwork;
import org.quorumkit.raft.Simulation;
import org.quorumkit.registry.ApprovedPlan;
import org.quorumkit.registry.MoveJournal;
import org.quorumkit.registry.Placement.Host;
import org.quorumkit.registry.RaftFleet;
import org.quorumkit.registry.RaftFleet.Route;
import org.quorumkit.registry.SpareSlots;
import org.quorumkit.registry.SpareSlots.Conditions;
import org.quorumkit.registry.SpareSlots.Spare;

void main(String[] args) throws Exception {
  var network = new SimulatedNetwork();
  var names = StateMachine.returningNewState("Dave", Codec.utf8(), (old, name) -> name);
  var total = StateMachine.returningNewState(0L, Codec.int64(), Long::sum);
  var wait = Duration.ofSeconds(6);

  try (var ledger =
          Simulation.group("ledger").voters("1", "2", "3").seed(42).openOn(network, names);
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
            new Route("ledger", Map.of("a", "1", "b", "2", "c", "3"), ledger::awaitLeader),
            new Route("inventory", Map.of("b", "1", "c", "2", "d", "3"), stock::awaitLeader),
            new Route("receipts", Map.of("a", "p", "c", "q", "e", "r"), receipts::awaitLeader));
    var fleet = new RaftFleet(hosts, routes, network::nowMillis);
    var spares =
        List.of(
            new Spare("ledger", "d", "4"),
            new Spare("inventory", "f", "4"),
            new Spare("receipts", "d", "s"));
    var slots = new SpareSlots(fleet, spares);

    var plan = fleet.inspect("c", wait).drain("sunday");
    plan.explain().forEach(IO::println);

    var approved =
        List.of(
            plan.approve("inventory", "4", 1),
            plan.approve("ledger", "4", 1),
            plan.approve("receipts", "s", 1));

    var file = Path.of(args[0], "sunday");
    var key = ApprovedPlan.save(file, 7, plan, approved);

    var saved = ApprovedPlan.open(file, key);
    var work = Path.of(args[0], "work");
    var run = MoveJournal.start(work, saved, slots);
    var ready = new Conditions(Set.of("a", "b", "c", "d", "e", "f"), List.of());

    ledger.awaitLeader().submit("Steve");
    receipts.awaitLeader().submit(1L);

    // The hosts stay up. Cut only the links that carry the blank form count.
    stock.isolate("1");
    stock.isolate("3");

    var report =
        run.apply(
            (slot, left) -> {
              var move = slot.approval();
              return switch (move.group()) {
                case "inventory" -> stock.startLearner(move.learner());
                case "ledger" -> ledger.startLearner(move.learner());
                case "receipts" -> receipts.startLearner(move.learner());
                default -> throw new IllegalArgumentException(move.group());
              };
            },
            () -> ready,
            wait);
    report.explain().forEach(IO::println);

    // Read past each removal using the receipt from that group.
    var removal = report.forGroup("ledger").attempt().orElseThrow().removed().orElseThrow();
    var print = report.forGroup("receipts").attempt().orElseThrow().removed().orElseThrow();
    IO.println("Name on D: " + ledger.peer("4").readAtLeast(removal, wait));
    IO.println("Print count on D: " + receipts.peer("s").readAtLeast(print, wait));

    stock.healNetwork();
    var view = stock.awaitLeader().requireLeadership().readMembership(wait);
    var before = saved.plan().forGroup("inventory").membership().orElseThrow();
    IO.println("Inventory at approval: " + before.voters());
    IO.println("Inventory now: " + view.voters());

    var ticket = ApprovedPlan.open(file, key);
    var history = MoveJournal.read(work, ticket, "ledger");
    IO.println("Ledger removal at " + history.removed().orElseThrow().index());
    IO.println(
        "Inventory stopped at " + MoveJournal.read(work, ticket, "inventory").last().stage());
  }
}
```

```text
inventory: add f in west, then remove c
ledger: add d in east, then remove c
receipts: add d in east, then remove c
inventory: TIMED_OUT at RESERVE
ledger: DONE at CHECK_THREE
receipts: DONE at CHECK_THREE
Name on D: Steve
Print count on D: 1
Inventory at approval: [1, 2, 3]
Inventory now: [1, 2, 3]
Ledger removal at 7
Inventory stopped at RESERVE
```

## Why is F still empty?

Alice marked all six hosts available. Only the links inside `inventory`
fail. Its voters get two seconds to confirm their list.
Nobody can reach a majority, so the [reservation book](./fleet.md)
leaves F free. The other two groups split the time left. Each runs
[its own move](./move.md) and checks both changes.

D now has two new voters. Its peer `4` can read the correction. Its peer
`s` can read the print count. Try passing `removal` to `s`. Check
`removal.group()`. Why does `readAtLeast` refuse the receipt?

## What still runs on C?

Peer `2` in `inventory` still has a vote. Leave C on. Update the host
map from fresh membership reads, check disk space and plan the last
move. Leave the old stores in place until the operator checks every
role on C. If [C loses power](./power-cut.md), follow the probes and
check which moves can still finish.

Try a fresh run with the two `isolate` calls removed. All three moves
can finish. To move just the ledger, approve only `ledger` and
end the program after `report.explain().forEach(IO::println)`. Which
rows say `not approved`?

Keep the report with `report.plan().id()`. Check each `attempt()`
for its readings, completed steps and receipts. If `inventory` reports
`UNKNOWN` at `ADD`, F can still gain a vote while `ledger` moves.
Ask the `inventory` leader what committed. After interruption,
`run.report()` includes the groups still waiting to start. Calling
`apply` again returns the saved report.

Use one operator and one book for this window. The controller keeps both
the report and reservations in memory. A restart needs operator review.
The host owns every replica. Use a monotonic clock on a live host.
Charge disk setup and probes to the time left. A slow callback can
use up the next group's time.

<span id="what-did-ada-approve" />

## What did Alice approve?

Alice keeps a separate maintenance ticket. It names the plan `sunday`,
its generation `7` and the SHA3-512 digest of [the file][saved]. Give
new work a fresh generation. Record the whole key on the ticket before
starting the first move. This program keeps the key in a local variable.

The file holds the inventory, probe reports, original voter lists,
planned moves and reasons to wait. For each approval, it records the learner,
failure margin and both voter lists Alice expects to see during the move.
The key, group and stage name one operation. Try changing the generation in the
key before `open`. Which groups start a learner?

Use a trusted directory on a filesystem that can sync files and
folders. The controller writes a new file and syncs its directory before
returning the key. Check the ticket if the file is missing, damaged
or already in use. The digest helps spot a file mix-up. The operator
controls who can approve work.

Reopening the plan tells us what Alice wanted. To learn what committed,
ask each leader for a fresh [membership read](./membership.md). A
fourth voter could belong to another move. Check the receipts and
[D's disk](./learner.md) before taking action. Never rerun the plan
just because the operator's machine restarted.

<span id="did-ada-get-the-receipt" />

## Did Alice get the receipt?

Look in `work`. Each approved group gets one file, numbered from zero
in plan order. `MoveJournal.start` creates the directory once. A second
start at the same path fails. Use one trusted path per ticket. Keep it
on storage that preserves completed writes. Restoring an old copy can
hide later calls.

Every file starts at `RESERVE`. The controller syncs each new stage before
making its call. A successful voter change puts its term and index in
the next record. Here Alice got the removal receipt for `ledger` at entry
7. A fresh read can tell her who votes today.

Suppose the last stage is `ADD`. Alice could have lost power just before
calling the leader or just after D got a vote. Leave D running. Read
the membership and check the disk assignment. A missing record gives
no permission to repeat a call. Leave damaged files for review.

Now [cut power to C after adding D](./review.md). What can the new
leader tell Alice about the last receipt?

[run]: https://github.com/bringhurst/quorumkit/blob/master/api/java/examples/org/quorumkit/registry/FleetRun.java
[journal]: https://github.com/bringhurst/quorumkit/blob/master/api/java/examples/org/quorumkit/registry/MoveJournal.java
[saved]: https://github.com/bringhurst/quorumkit/blob/master/api/java/examples/org/quorumkit/registry/ApprovedPlan.java
