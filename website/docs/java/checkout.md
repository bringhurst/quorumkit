---
sidebar_label: 'Java: ABD and a log at checkout'
---

# Which name goes on Ada's receipt?

Ada sees *Steve* and takes ticket 7. The cashier writes down the order.
Someone changes the sign to *Shirley* before the sale goes through.
Which name did Ada buy?

Decide that in the shop. Here Ada buys what she saw. A [ticket][checkout]
keeps the first spelling. A [cashier][cashiers] takes the order. The
[printer] gives Ada one copy, even if the caller asks twice. Which of
those three jobs needs to know how many votes it takes to sell a name?

Save this as `CounterSale.java` in `api/java/`. Use the [same tools](./first-order.md#open-for-business)
as before. The second JAR contains the shop's checkout and till.

```sh
./gradlew build
java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
    -cp build/libs/quorumkit-all.jar:build/libs/quorumkit-examples.jar CounterSale.java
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
  var club = Paxos.majority("club", 1);
  var wait = Duration.ofSeconds(5);

  try (var sign =
          door.createClient(0, org.quorumkit.abd.Store.inMemory(), "Steve", Codec.utf8(), network);
      var orders = club.createClient(0, Journal.memory(), Till.machine(), network);
      var gifts = Raft.inMemory("gifts").open(Till.machine())) {
    var checkout = new Checkout(sign::read, Cashiers.orders(orders), printer::printOnce);
    var ada = new Ticket("club", "Ada", 7);
    var deadline = Deadline.after(wait);
    var saved = checkout.capture(ada, deadline);
    sign.write("Shirley");
    checkout.place(ada, deadline);

    // A new caller finds the order Ada saved. The first reply went missing.
    var copy = new Ticket("club", saved);
    checkout.place(copy, Deadline.after(wait));
    IO.println("Club slips: " + printer.tray().size());
    IO.println("Club balance: $" + orders.readWithQuorum().balance());

    var giftShop = new Checkout(sign::read, Cashiers.orders(gifts), printer::printOnce);
    var bo = new Ticket("gifts", "Bo", 7);
    try {
      giftShop.place(bo, Deadline.after(Duration.ZERO));
    } catch (TimeoutException expired) {
      IO.println("Bo needs more time");
    }
    giftShop.place(bo, Deadline.after(wait));
    for (var receipt : printer.tray()) {
      IO.println(receipt.order().customer() + " bought " + receipt.order().name());
    }
  }
}
```

```text
Club slips: 1
Club balance: $99
Bo needs more time
Ada bought Steve
Bo bought Shirley
```

## Where would you cut the power?

Try each line with [the same tests][tests] at both cashiers. `place`
calls `capture` for you on a new ticket. A shop that needs to survive a
caller crash can call `capture` first and save the group and order on a
durable ticket before any sale. Our example keeps them in memory.

| The customer leaves… | What to do on return |
| --- | --- |
| During the read | With no spelling on the ticket, read the sign again. |
| After capture | Use the saved spelling, customer, number and group. |
| After admission | A `SaleUnknownException` or `InterruptedSaleException` can leave a charge. Give the same order to the same book. |
| During printing | Look at `ticket.result()`. A saved receipt lets `place` retry just the print. |

One monotonic deadline covers an attempt. Every step gets the time left.
The shop rounds down to whole milliseconds at the cashier. The interrupt
flag stays set. Stop the attempt and let the caller decide when to retry.
A slot assignment never reaches the printer. The [guide test][guide]
asks `javac` to try that wiring.

The printer keys a slip by group, customer and order number. Its tray
is the entire effect here. A real printer needs its own way to recognize
an old request after a restart. Each till keeps [the original sale](./retry.md).
Giving the club ticket to the gift shop fails before either book changes.

## What did we buy?

The name was a snapshot. If the club pays only while the sign still says
*Steve*, put the name, the check and the sale in one replicated transition.
A second read would leave another gap before the charge. An atomic change
across the sign, till and printer would need its own protocol.

Try switching just the sign to `Cashiers.sign(replica)`. Give it a Raft
replica whose state is the current name. The adapter takes a quorum read.
The same checkout can still use either book.

[checkout]: https://github.com/bringhurst/quorumkit/blob/master/api/java/examples/org/quorumkit/registry/Checkout.java
[cashiers]: https://github.com/bringhurst/quorumkit/blob/master/api/java/examples/org/quorumkit/registry/Cashiers.java
[printer]: https://github.com/bringhurst/quorumkit/blob/master/api/java/examples/org/quorumkit/registry/ReceiptPrinter.java
[tests]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/test/java/org/quorumkit/registry/CheckoutTest.java
[guide]: https://github.com/bringhurst/quorumkit/blob/master/api/java/test-guide.sh
