---
sidebar_label: 'Java: Printer directory'
description: Show a SWIM warning beside one printer registration. Follow its lock through a missed probe, a Raft election and session expiry.
---

# Which printer missed the ping?

Ada's printer at `press.moon:9100` goes quiet. Bo registers a new
printer at the same address. A marks node 47 dead. Which line in the
directory gets the warning? Who holds the lock on the print queue?

## Look up the ticket

Run three simulated Raft voters and one SWIM observer in one JVM.
They share a monotonic clock in milliseconds. The shop assigns node 47 to Ada's
printer and 88 to Bo's. Both sessions can reach the coordination
service. Drop A's ping to 47.

Save this as `Printers.java` in `api/java/`. Follow the
[Java setup](./first-order.md#open-for-business). The second JAR contains
the shop's [PrinterDirectory][directory].

```sh
./gradlew build -Pswim=true
java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
  -cp build/libs/quorumkit-all.jar:build/libs/quorumkit-examples.jar Printers.java
```

```java
import java.time.Duration;
import java.util.List;
import java.util.Map;
import org.quorumkit.coordination.Coordination;
import org.quorumkit.coordination.Tree;
import org.quorumkit.machine.Codec;
import org.quorumkit.raft.Simulation;
import org.quorumkit.registry.PrinterDirectory;
import org.quorumkit.swim.Report;
import org.quorumkit.swim.Report.Health;
import org.quorumkit.swim.Swim;

void main() throws InterruptedException {
  var plan = Simulation.group("press").voters("p", "q", "r").seed(42);
  var idle = Duration.ofSeconds(5);
  var address = "press.moon:9100";
  var probes = new Swim(3, 10, 50, 3, 2);
  var peers = List.of(new Report(47, 0, Health.ALIVE), new Report(88, 0, Health.ALIVE));

  try (var group = plan.open(Tree.stateMachine())) {
    var service = Coordination.serve(group, idle);

    try (var ada = Coordination.connect(service);
        var bo = Coordination.connect(service);
        var old = ada.members("/printers", Codec.utf8()).register(address);
        var lock = ada.fencedLock("/queue").acquire(idle);
        var next = bo.members("/printers", Codec.utf8()).register(address);
        var a = probes.open(31, 1, group.nowMillis(), peers)) {
      var printers = bo.members("/printers", Codec.utf8());
      var nodes = Map.of(old.version(), 47L, next.version(), 88L);
      var display = new PrinterDirectory(printers, 31, nodes);
      a.lastStep().changes().forEach(display::observe);

      var ping = a.probe(group.nowMillis(), 47);
      group.advanceTime(Duration.ofMillis(10));
      var miss = a.timeout(group.nowMillis(), ping.timers().getFirst());
      miss.changes().forEach(display::observe);

      group.advanceTime(Duration.ofMillis(50));
      var death = a.timeout(group.nowMillis(), miss.timers().getFirst());
      death.changes().forEach(display::observe);

      for (var entry : display.list(group::nowMillis)) {
        var warning = entry.warning().map(w -> w.view().report().state().name());
        long node = entry.node().orElseThrow();
        IO.println(node + " " + entry.printer().value() + " " + warning.orElse("-"));
      }

      IO.println("Ada holds the lock: " + lock.isLive());
    }
  }
}
```

```text
47 press.moon:9100 DEAD
88 press.moon:9100 -
Ada holds the lock: true
```

`Members.list()` gives Bo two paths in creation order. Each read gives
him an address and its version. The example pairs `Registration.version()`
with a node ID from the shop's inventory. Use tickets from one tree.
Two trees can issue the same path and revision numbers.

An edit changes the version even if someone writes the same address.
A printer that leaves between the list and its read can disappear from
the display.

`DEAD` means A's [grace period](../swim/reports.md) ran out. The dash
means A has no current warning. The display drops warnings older than
ten seconds. A has yet to send a single ping to 88. Authenticate the
peer at the address before you send a job. See [what happens to a
ping for 47](./reuse-port.md) when 88 starts listening on that port.

## Who can print?

Leave Ada's job in flight and crash the Raft leader:

```sh
./gradlew test -Pswim=true --tests org.quorumkit.registry.ProbePrinterTest
```

In [the test][test], the first sweep in the new term starts a fresh
five-second interval for each session. Bo tries to take the lock and
times out. He renews his session. Ada stays quiet. When the service
commits her expiry, both her printer registration and her place in
the queue disappear. Bo takes the lock and gets a higher
[fencing token](./printer.md).

The test models the printer's inbox with two persistent paths. Only
the printer writes them. It saves Bo's token at `/fence`. Ada's job
tries to create `/page` in a transaction that checks the version of
`/fence` from Ada's turn. The check fails. Bo's job checks the new
version and creates `/page` with the name `Shirley`.
[Move Ada's job up one step](../recipes/fenced-work.md). Can it still land?

[directory]: https://github.com/bringhurst/quorumkit/blob/master/api/java/examples/org/quorumkit/registry/PrinterDirectory.java
[test]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/test/java/org/quorumkit/registry/ProbePrinterTest.java
