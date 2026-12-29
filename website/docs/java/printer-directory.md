---
sidebar_label: 'Java: Printer directory'
description: Show a SWIM warning beside one printer registration. Follow its lock through a missed probe, a Raft election and session expiry.
---

# Which printer missed the ping?

The repair crew has installed Bob's new printer at the address on
Alice's old one. Both registrations say `press.example:9100`. Alice
still holds the lock on the print queue.

Desk A marks node 47 dead. Where would you put the warning? Would
you give Bob the lock?

## Look up the ticket

Run three simulated Raft voters and one SWIM observer in one JVM.
They share a monotonic clock in milliseconds. The program assigns node 47 to Alice's
printer and 88 to Bob's. Both sessions can reach the coordination
service. Drop A's ping to 47.

Save this as `Printers.java` in `api/java/`. Follow the
[Java setup](./first-order.md#open-for-business). The second JAR contains
the Registry’s [PrinterDirectory][directory].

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
  var address = "press.example:9100";
  var probes = new Swim(3, 10, 50, 3, 2);
  var peers = List.of(new Report(47, 0, Health.ALIVE), new Report(88, 0, Health.ALIVE));

  try (var group = plan.open(Tree.stateMachine())) {
    var service = Coordination.serve(group, idle);

    try (var alice = Coordination.connect(service);
        var bob = Coordination.connect(service);
        var old = alice.members("/printers", Codec.utf8()).register(address);
        var lock = alice.fencedLock("/queue").acquire(idle);
        var next = bob.members("/printers", Codec.utf8()).register(address);
        var a = probes.open(31, 1, group.nowMillis(), peers)) {
      var printers = bob.members("/printers", Codec.utf8());
      // The addresses match. Only the registration versions tell the printers apart.
      var nodes = Map.of(old.version(), 47L, next.version(), 88L);
      var display = new PrinterDirectory(printers, 31, nodes);
      a.lastStep().changes().forEach(display::observe);

      // Discard the outgoing ping. Run both timers without delivering any replies.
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

      IO.println("Alice holds the lock: " + lock.isLive());
    }
  }
}
```

```text
47 press.example:9100 DEAD
88 press.example:9100 -
Alice holds the lock: true
```

`Members.list()` gives Bob two paths in creation order. Each read gives
him an address and its version. The example pairs `Registration.version()`
with a node ID from the host list. Use tickets from one tree.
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

Leave Alice's job in flight and crash the Raft leader:

```sh
./gradlew test -Pswim=true --tests org.quorumkit.registry.ProbePrinterTest
```

In [the test][test], the first sweep in the new term starts a fresh
five-second interval for each session. Bob tries to take the lock and
times out. He renews his session. Alice stays quiet. When the service
commits her expiry, both her printer registration and her place in
the queue disappear. Bob takes the lock and gets a higher
[fencing token](./printer.md).

The test models the printer's inbox with two persistent paths. Only
the printer writes them. It saves Bob's token at `/fence`. Alice's job
tries to create `/page` in a transaction that checks the version of
`/fence` from Alice's turn. The check fails. Bob's job checks the new
version and creates `/page` with the name `Shirley`.
[Move Alice's job up one step](../recipes/fenced-work.md). Can it still land?

[directory]: https://github.com/bringhurst/quorumkit/blob/master/api/java/examples/org/quorumkit/registry/PrinterDirectory.java
[test]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/test/java/org/quorumkit/registry/ProbePrinterTest.java
