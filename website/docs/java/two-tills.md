---
sidebar_label: 'Java: One rule on two logs'
description: Run one Java state machine on two independent logs and compare the receipts.
---

# Does closing one till close the shop?

The Moon shop has two tills. Each starts at zero. Ada pays three dollars
at the front desk. Bo pays two at the back. We gave both tills the same
Java object. Will Bo's receipt say two or five?

[Build the Java library](./first-order.md#open-for-business) and save
this as `Tills.java` in `api/java/`.

```java
import java.io.IOException;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.paxos.Paxos;
import org.quorumkit.raft.Simulation;

void main() throws IOException, InterruptedException {
  var till = StateMachine.returningNewState(0L, Codec.int64(), Long::sum);
  var frontDesk = Simulation.group("front").voters("a", "b", "c").seed(42);
  var backDesk = Paxos.majority("back", 3);

  try (var front = frontDesk.open(till)) {
    var cashier = front.awaitLeader();
    IO.println(cashier.submit(3L));

    try (var back = new org.quorumkit.paxos.Simulation<>(backDesk, 42, till)) {
      back.prepare(0);
      back.drain();
      back.submit(0, 2L);
      back.drain();
      IO.println(back.applied(0).getLast().result());
    }

    IO.println(cashier.submit(1L));
  }
}
```

```sh
java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
  -cp build/libs/quorumkit-all.jar Tills.java
```

```text
3
2
4
```

`Long::sum` tells a till how to add a sale. Each log starts with its
own zero. Closing the back desk leaves three dollars in the front till.
The next dollar brings that total to four.

## When can we print?

At the front, `submit` waits for Raft to commit the sale and apply it
here. The caller gets the new total.

At the back, the Paxos simulation lets us stop between packets. Try
printing the number returned by `back.submit`. It's **1**, the slot
assigned to Bo's order. Look at `back.applied(0)` before the second
`drain`. The list is still empty.

We have one order at the back desk, so the last result belongs to Bo.
A busy shop needs to match the order number too. [Lose a receipt](./lost-receipt.md)
to see why a slot alone can't tell you who paid.
