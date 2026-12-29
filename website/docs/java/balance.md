---
sidebar_label: 'Java: Ask for the balance'
---

# Can the old cashier answer Bo?

Start the club's account at $100. Cut the line to cashier A. B takes
over and spends a dollar for Ada. Now Bo asks A how much money is left.
A still thinks it runs the shop. What does A see? Can it finish a read?

[Build the Java library](./first-order.md#open-for-business) and save
this as `Balance.java` in `api/java/`.

```java
import java.io.IOException;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.paxos.Paxos;
import org.quorumkit.paxos.Simulation;

void main() throws IOException {
  var till = StateMachine.returningNewState(100L, Codec.int64(), Long::sum);
  try (var shop = new Simulation<>(Paxos.majority("club", 3), 42, till)) {
    shop.prepare(0);
    shop.drain();
    shop.isolate(0);
    shop.prepare(1);
    shop.drain();
    shop.submit(1, -1L);
    shop.drain();

    IO.println("A sees $" + shop.readLocal(0));
    var first = shop.beginReadBarrier(0);
    shop.drain();
    IO.println("A can answer: " + shop.readThrough(0, first).isPresent());

    var retry = shop.beginReadBarrier(1);
    shop.drain();
    var balance = shop.readThrough(1, retry).orElseThrow();
    IO.println("B answers $" + balance.state());

    shop.healNetwork();
    shop.retry(1);
    shop.drain();
    IO.println("A sees $" + shop.readLocal(0));
    IO.println("A's ticket won: " + shop.readThrough(0, first).isPresent());
  }
}
```

```sh
java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
  -cp build/libs/quorumkit-all.jar Balance.java
```

```text
A sees $100
A can answer: false
B answers $99
A sees $99
A's ticket won: false
```

## Why is A's ticket still out?

A asked for slot 1. B already spent that slot on Ada's order. The new
read at B gets slot 2. Both cashiers eventually see both entries. Only
B's ticket matches the marker in slot 2.

A [ticket][ticket] names a group, a slot and the ballot that introduced
the marker. A later leader can carry it through a takeover. The learner
waits for the exact marker and applies the prefix through that slot.
`readThrough` returns the state at the time you check. It can include
later orders too. A ticket from yesterday says nothing about sales this
morning. [Follow the proof](../paxos/log.md#how-fresh-is-the-balance).

## Run the step driver

1. Call `peer.beginReadBarrier()` on a prepared [replica][replica]
   after the customer asks. Keep `step.startedRead().orElseThrow()`.
2. Handle every step, including the starting step. Send its packets,
   process the applied orders and check `step.barriers()` for the ticket.
3. Call `peer.readThrough(ticket)` to take the answer. On timeout tell
   the caller the read failed. Give each new attempt a fresh ticket.
   `readLocal()` is useful for checking how far A has fallen behind.

Try [the takeover test][test]. Lose power after two peers have saved
the marker. Can the third peer recover it and finish the read?

[ticket]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/main/java/org/quorumkit/paxos/ReadBarrier.java
[replica]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/main/java/org/quorumkit/paxos/Replica.java
[test]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/test/java/org/quorumkit/paxos/ReadTest.java
