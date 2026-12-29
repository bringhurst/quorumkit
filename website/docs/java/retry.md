---
sidebar_label: 'Java: Retry a sale'
---

# Can we charge Ada twice?

The astronomy club puts $100 on the counter. Each member can spend a
dollar to name the Moon. Ada buys *Steve*. The cashier loses power
[before Ada gets her receipt](./lost-receipt.md). Bo buys *Shirley*.
Ada tries again. How much money does the club have left? What balance
should Ada see on her receipt?

Ask Ada to keep her order number. She gives the next cashier the same
three things: her name, number 7 and *Steve*. Bo has a number 7 too.

Save this as `Copy.java` in `api/java/`. Use the [same tools](./first-order.md#open-for-business)
as before. The second JAR contains the shop's [Till][till].

```sh
./gradlew build
java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
    -cp build/libs/quorumkit-all.jar:build/libs/quorumkit-examples.jar Copy.java
```

```java
import java.io.IOException;
import org.quorumkit.paxos.Paxos;
import org.quorumkit.paxos.Simulation;
import org.quorumkit.registry.Till;
import org.quorumkit.registry.Till.Order;
import org.quorumkit.registry.Till.Receipt;

void main() throws IOException {
  var ada = new Order("Ada", 7, "Steve");
  var bo = new Order("Bo", 7, "Shirley");

  try (var shop = new Simulation<>(Paxos.majority("club", 3), 42, Till.machine())) {
    shop.prepare(0);
    shop.drain();
    IO.println("First slot: " + shop.submit(0, ada));
    shop.deliverNext();
    shop.crash(0);

    shop.prepare(2);
    shop.drain();
    shop.submit(2, bo);
    shop.drain();
    long retry = shop.submit(2, ada);
    IO.println("Second slot: " + retry);
    shop.drain();

    for (var sale : shop.applied(2)) {
      if (sale.slot() == retry
          && sale.command().equals(ada)
          && sale.result() instanceof Receipt copy) {
        IO.println("Ada's receipt: $" + copy.balance());
      }
    }
    IO.println("In the till: $" + shop.readLocal(2).balance());
  }
}
```

```text
First slot: 1
Second slot: 3
Ada's receipt: $99
In the till: $98
```

## Which number survives a retry?

Slot 1 belongs to the log. Number 7 belongs to Ada. A slot assignment
can still fall through. Drop both accepts before the crash and Bo can
get slot 1. Check the order on every applied result before handing it
to a customer. In a live shop check the results of every step, including
`prepare` and `receive`.

In this run the next leader recovers Ada's order. Slot 1 debits the
account and saves the order and its result together. Slot 2 charges Bo.
Slot 3 looks up Ada's number, checks the spelling and hands back the
original result. Try changing the spelling to *Shirley* on the retry.
The till returns `NUMBER_IN_USE` and leaves the money alone.

The club makes one deposit. Its book has room for all 100 sales. Keep
those receipts for the life of the account, even after the last dollar
is gone. Replaying the book never calls a printer. A printer needs its
own record of the customer and order numbers it has printed.

## What survives a restart?

This Paxos peer replays the log. A new group can [save the till](./checkpoint.md)
with a checkpoint. Raft can [save a snapshot](./restart.md) with the same
rule. Each copy carries every order and the balance at the time of sale.
[Run the recovery tests][tests] and look for
Ada's $99 after Bo has spent another dollar. See [Ongaro's dissertation,
section 6.3][clients] for the cost of keeping old answers.

[till]: https://github.com/bringhurst/quorumkit/blob/master/api/java/examples/org/quorumkit/registry/Till.java
[tests]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/test/java/org/quorumkit/registry/TillTest.java
[clients]: https://web.stanford.edu/~ouster/cgi-bin/papers/OngaroPhD.pdf
