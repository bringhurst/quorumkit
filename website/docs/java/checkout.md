---
sidebar_label: 'Java: Print a certified copy'
---

# Which name goes on Alice's receipt?

Alice takes ticket 7 for a certified copy of the inspection notice.
The board says *Steve*. Before the front desk files her request, the
board changes to *Shirley*.

The Registry prints the name it saw when it opened the [ticket][checkout].
What if the printer gets the job twice? And what will it print for Bob
when he turns up with another ticket 7?

Start with an ABD board and two $100 funds. The north office keeps its
fee book on Paxos. The south office uses Raft. Each group has one voter
and runs in this JVM. The [cashiers] handle the protocol calls. Both
offices share a [printer].

Save this as `CertifiedCopy.java` in `api/java/`. Follow the
[Java setup](./correction.md#getting-started) to build both JARs.

```sh
./gradlew build
java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
    -cp build/libs/quorumkit-all.jar:build/libs/quorumkit-examples.jar CertifiedCopy.java
```

```java
import java.time.Duration;
import java.util.concurrent.TimeoutException;
import org.quorumkit.abd.Abd;
import org.quorumkit.machine.Codec;
import org.quorumkit.paxos.Journal;
import org.quorumkit.paxos.Paxos;
import org.quorumkit.raft.Raft;
import org.quorumkit.registry.Cashiers;
import org.quorumkit.registry.Checkout;
import org.quorumkit.registry.Checkout.Deadline;
import org.quorumkit.registry.Checkout.Ticket;
import org.quorumkit.registry.ReceiptPrinter;
import org.quorumkit.registry.RegistryNetwork;
import org.quorumkit.registry.Till;

void main() throws Exception {
  var network = new RegistryNetwork();
  var printer = new ReceiptPrinter();
  var door = Abd.singleWriter("sign", 1, 0);
  var north = Paxos.majority("north", 1);
  var wait = Duration.ofSeconds(5);

  try (var sign =
          door.createClient(0, org.quorumkit.abd.Store.inMemory(), "Steve", Codec.utf8(), network);
      var fees = north.createClient(0, Journal.memory(), Till.machine(), network);
      var south = Raft.inMemory("south").open(Till.machine())) {
    var checkout = new Checkout(sign::read, Cashiers.fees(fees), printer::printOnce);
    var alice = new Ticket("north", "Alice", 7);
    var deadline = Deadline.after(wait);

    // Change the board after capture. Filing must still use Steve.
    var saved = checkout.capture(alice, deadline);
    sign.write("Shirley");
    checkout.place(alice, deadline);

    // Lose the first reply. A new caller knows only the group and the saved request.
    var copy = new Ticket("north", saved);
    checkout.place(copy, Deadline.after(wait));
    IO.println("North tray entries: " + printer.tray().size());
    IO.println("North balance: $" + fees.readWithQuorum().balance());

    var second = new Checkout(sign::read, Cashiers.fees(south), printer::printOnce);
    var bob = new Ticket("south", "Bob", 7);
    try {
      second.place(bob, Deadline.after(Duration.ZERO));
    } catch (TimeoutException expired) {
      IO.println("Bob needs more time");
    }

    second.place(bob, Deadline.after(wait));
    for (var receipt : printer.tray()) {
      IO.println(receipt.request().applicant() + ": " + receipt.request().name());
    }
  }
}
```

```text
North tray entries: 1
North balance: $99
Bob needs more time
Alice: Steve
Bob: Shirley
```

## Where would you cut the power?

Try each line with [the same tests][tests] at both cashiers. `place`
calls `capture` for you on a new ticket. To survive a caller crash, use `capture` first.
Save the group and request on disk before filing. This example keeps
them in memory.

| The caller leaves… | What to do on return |
| --- | --- |
| During the read | With no spelling on the ticket, read the sign again. |
| After capture | Use the saved spelling, applicant, number and group. |
| After admission | A `ChargeUnknownException` or `InterruptedChargeException` can leave a charge. Give the same request to the same book. |
| During printing | Look at `ticket.result()`. A saved receipt lets `place` retry just the print. |

One monotonic deadline covers an attempt. Every step gets the time left.
The cashier rounds down to whole milliseconds. The interrupt
flag stays set. Stop the attempt and let the caller decide when to retry.
A slot assignment never reaches the printer. The [guide test][guide]
asks `javac` to try that wiring.

The printer recognizes a job by group, applicant and request number. Its tray
is the entire effect here. A real printer needs its own way to recognize
an old request after a restart. Each till keeps [the original receipt](./retry.md).
Try giving the north ticket to the south desk. It fails before either book changes.

## Which disk can answer the question?

Try the [three-store drill][recovery]. The sign uses one ABD peer.
The fee book and the printer each use a separate one-voter Raft group.
All three stores survive a restart. Alice keeps the original ticket.

Pause the sign's next save after Alice reads Steve. Let the cashier
charge her dollar. Cut the printer connection just before it accepts
the job. Repeat with the connection cut just after acceptance. In both
runs the cashier and printer take snapshots before the sign finishes
saving Shirley.

After reopening each store, check the following evidence:

| Question | Where to look | Result |
| --- | --- | --- |
| What name is on the board now? | ABD read | Shirley |
| Did the fund pay for Alice's copy? | Retry the saved request at the original book | Steve and a balance of $99 |
| Did the printer accept it? | Read the printer's job for the book, Alice and ticket 7 | Missing in the first run. Steve and $99 in the second. |

The printer records acceptance by creating a persistent [tree node](./cover.md#what-survives-a-restart).
Check that record before sending another job. The first run creates it
on retry. The second leaves the original version alone. Each run ends
with one job and one charge. Keep the job history as long as clients
can retry. If its latest copy is missing, stop and reconcile the tray.
A physical printer also needs to record which jobs reached paper.

The three disks describe different instants. To restore the entire
office to one instant, the service would need a coordinated cut or a
record of the requests and effects that crossed those cuts.

<span id="what-did-we-buy" />

## When must the spelling match?

Alice paid for a copy of the notice she saw. Suppose the fund can pay
only while the board still says *Steve*. Put the name, the check and
the charge in one replicated transition.
A second read would leave another gap before the charge. An atomic change
across the sign, till and printer would need its own protocol.

Try switching just the board to `Cashiers.sign(replica)`. Give it a Raft
replica whose state is the current name. The adapter takes a quorum read.
The same checkout can still use either book.

[checkout]: https://github.com/bringhurst/quorumkit/blob/master/api/java/examples/org/quorumkit/registry/Checkout.java
[cashiers]: https://github.com/bringhurst/quorumkit/blob/master/api/java/examples/org/quorumkit/registry/Cashiers.java
[printer]: https://github.com/bringhurst/quorumkit/blob/master/api/java/examples/org/quorumkit/registry/ReceiptPrinter.java
[tests]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/test/java/org/quorumkit/registry/CheckoutTest.java
[guide]: https://github.com/bringhurst/quorumkit/blob/master/api/java/test-guide.sh
[recovery]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/test/java/org/quorumkit/registry/CheckoutRecoveryTest.java
