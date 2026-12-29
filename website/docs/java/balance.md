---
sidebar_label: 'Java: Ask for the balance'
---

# Can the old leader answer Bob?

The Registry has $100 for certified copies. Cut the line to the front
desk A. Desk B takes over and charges $1 for Alice's copy. Bob asks A
how much money is left. A still thinks it leads the group.

Predict two answers. How much does A see? How much can A promise Bob?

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
  try (var book = new Simulation<>(Paxos.majority("fees", 3), 42, till)) {
    book.prepare(0);
    book.drain();

    // Keep A running so it can try a read with its old ballot.
    book.isolate(0);
    book.prepare(1);
    book.drain();
    book.submit(1, -1L);
    book.drain();

    IO.println("A sees $" + book.readLocal(0));
    var first = book.beginReadBarrier(0);
    book.drain();
    IO.println("A can answer: " + book.readThrough(0, first).isPresent());

    var retry = book.beginReadBarrier(1);
    book.drain();
    var balance = book.readThrough(1, retry).orElseThrow();
    IO.println("B answers $" + balance.state());

    book.healNetwork();
    book.retry(1);
    book.drain();
    IO.println("A sees $" + book.readLocal(0));
    IO.println("A's ticket won: " + book.readThrough(0, first).isPresent());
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

A asked for slot 1. B used that slot for Alice's fee. The new
read at B gets slot 2. Both desks eventually see both entries. Only
B's ticket matches the marker in slot 2.

A [ticket][ticket] names a group, a slot and the ballot that introduced
the marker. A later leader can carry it through a takeover. The learner
waits for the exact marker and applies the prefix through that slot.
`readThrough` returns the state at the time you check. It can include
later fees too. A ticket from yesterday says nothing about charges this
morning. [Follow the proof](../paxos/log.md#how-fresh-is-the-balance).

## Run the step driver

1. Call `peer.beginReadBarrier()` on a prepared [replica][replica]
   after Bob asks. Keep `step.startedRead().orElseThrow()`.
2. Handle every step, including the starting step. Send its packets,
   process the applied entries and check `step.barriers()` for the ticket.
3. Call `peer.readThrough(ticket)` to take the answer. On timeout tell
   the caller the read failed. Give each new attempt a fresh ticket.
   `readLocal()` is useful for checking how far A has fallen behind.

Try [the takeover test][test]. Lose power after two peers have saved
the marker. Can the third peer recover it and finish the read?

[ticket]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/main/java/org/quorumkit/paxos/ReadBarrier.java
[replica]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/main/java/org/quorumkit/paxos/Replica.java
[test]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/test/java/org/quorumkit/paxos/ReadTest.java
