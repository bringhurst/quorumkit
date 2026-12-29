---
sidebar_label: 'Java: One rule on two logs'
description: Run one Java fee counter on two logs and compare the receipts.
---

# Does closing one till stop the other?

The Registry opens two fee counters with the same Java object. Each
starts at zero. Alice pays $3 at the front desk. Bob pays $2 at the
back. Will Bob's receipt say two or five?

Close the back desk. Can the front desk still take another dollar?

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
    var leader = front.awaitLeader();
    IO.println(leader.submit(3L));

    try (var back = new org.quorumkit.paxos.Simulation<>(backDesk, 42, till)) {
      back.prepare(0);
      back.drain();
      // submit gives us a slot. Wait for the voters before reading the total.
      back.submit(0, 2L);
      back.drain();
      IO.println(back.applied(0).getLast().result());
    }

    IO.println(leader.submit(1L));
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

`Long::sum` tells a till how to add a fee. Each log starts with its
own zero. Closing the back desk leaves three dollars in the front till.
The next dollar brings that total to four.

## When can we print?

At the front, `submit` waits for Raft to commit the fee and apply it
here. The caller gets the new total.

At the back, the Paxos simulation lets us stop between packets. Try
printing the number returned by `back.submit`. It's **1**, the slot
assigned to Bob's payment. Look at `back.applied(0)` before the second
`drain`. The list is still empty.

Only Bob used the back desk. With several callers, match each result
to its slot and request. [Lose a receipt](./lost-receipt.md)
to see why a slot alone can't tell you who paid.
