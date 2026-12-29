---
sidebar_label: 'Java: Retry a charge'
---

# Can we charge Alice twice?

The National Goose Registry has set aside $100 for certified copies.
Each copy costs $1. Alice files request 7 for Steve. The lights go out
[before she gets her receipt](./lost-receipt.md).

Bob files request 7 for Shirley. He gets his copy.

Alice files request 7 for Steve again. What balance belongs on her
receipt? How much money is left in the fund?

Write down both answers. Save this as `Copy.java` in `api/java/`.
Use the [Java build tools](./first-order.md#open-for-business). The
examples JAR contains the Registry's [Till][till].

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
import org.quorumkit.registry.Till.Receipt;
import org.quorumkit.registry.Till.Request;

void main() throws IOException {
  var alice = new Request("Alice", 7, "Steve");
  var bob = new Request("Bob", 7, "Shirley");

  try (var book = new Simulation<>(Paxos.majority("fees", 3), 42, Till.machine())) {
    book.prepare(0);
    book.drain();

    IO.println("Alice filed in slot " + book.submit(0, alice));
    // One other desk saves the vote. Its reply is still in flight when the lights go out.
    book.deliverNext();
    book.crash(0);

    book.prepare(2);
    book.drain();

    IO.println("Bob filed in slot " + book.submit(2, bob));
    book.drain();

    long retry = book.submit(2, alice);
    IO.println("Alice retried in slot " + retry);
    book.drain();

    // The last receipt in the book belongs to Bob. Match this call to its own slot.
    for (var charge : book.applied(2)) {
      if (charge.slot() == retry
          && charge.command().equals(alice)
          && charge.result() instanceof Receipt copy) {
        IO.println("Alice's receipt: $" + copy.balance());
      }
    }
    IO.println("In the fund: $" + book.readLocal(2).balance());
  }
}
```

```text
Alice filed in slot 1
Bob filed in slot 2
Alice retried in slot 3
Alice's receipt: $99
In the fund: $98
```

## Which number survives a retry?

A slot belongs to the log. A request number belongs to an applicant.
Alice and Bob may both use 7. The fee book looks up the pair `(Alice, 7)`
before spending a dollar. It also checks the spelling on the ticket.

Peer 2 recovers Alice's first request in slot 1. Applying it saves
her $99 receipt with the charge. Bob spends the next dollar in slot 2.
Slot 3 returns Alice's receipt. That explains how the desk can print
$99 with only $98 left in the fund.

Try changing the spelling on Alice's retry to *Shirley*. The till
returns `NUMBER_IN_USE`. The example prints a balance for the fund
and skips the receipt line. Why?

Now drop both accepts before the crash. Bob can get slot 1. A slot
assignment alone promises no result. Match the command and slot on
each applied result. With a live voter, check every step, including
`prepare` and `receive`.

The fund gets one deposit. All 100 receipts fit in the book. Keep them
even after the last dollar goes. Replaying the log must never start the
printer. [Follow Alice's ticket to the tray](./checkout.md) to see where
the printer checks for duplicates.

## What survives a restart?

This Paxos peer replays the log. A new group can [save the till](./checkpoint.md)
with a checkpoint. Raft can [save a snapshot](./restart.md) with the same
rule. Each copy carries every request and the balance after each charge.
[Run the recovery tests][tests] and look for
Alice's $99 after Bob has spent another dollar. See [Ongaro's dissertation,
section 6.3][clients] for the cost of keeping old answers.

[till]: https://github.com/bringhurst/quorumkit/blob/master/api/java/examples/org/quorumkit/registry/Till.java
[tests]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/test/java/org/quorumkit/registry/TillTest.java
[clients]: https://web.stanford.edu/~ouster/cgi-bin/papers/OngaroPhD.pdf
