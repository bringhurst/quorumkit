---
sidebar_label: 'Java: Follow the ring'
---

# What did B save before lunch?

Gale appeared on last year's cover. Alice proposes *Steve* for this
year. Bob proposes *Shirley*. Two of the three desks have to agree.

The north office A sends Steve to the front desk B and hears nothing
back. At noon the ferry office C takes over. Start at C and follow
Bob's proposal. Which desk remembers Alice's?

- Morning: A → B → C → A
- Lunch: C → B → A → C

B has the second vote on both paths. Try losing the announcement from
B. Then move the power cut one line earlier, before B votes.

Save this as `Drawing.java` in `api/java/`. Use the
[Java build tools](./correction.md#getting-started).

```sh
./gradlew build
java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
    -cp build/libs/quorumkit-all.jar Drawing.java
```

```java
import java.io.IOException;
import java.util.List;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.paxos.Store;
import org.quorumkit.paxos.ring.Hop;
import org.quorumkit.paxos.ring.Unicast;

byte[] send(Hop<String, String> step) {
  return step.outgoing().getFirst().bytes();
}

void main() throws IOException {
  var drawing = new Unicast("book", 3);
  var names = StateMachine.returningNewState("Gale", Codec.utf8(), (before, name) -> name);
  var notebook = Store.memory();
  try (var a = drawing.create(0, Store.memory(), names);
      var c = drawing.create(2, Store.memory(), names)) {
    try (var b = drawing.create(1, notebook, names)) {
      var start = a.propose(List.of(0, 1, 2), "Steve");
      var promise = b.receive(0, send(start));
      var vote = a.receive(1, send(promise));
      // B saves the second vote. Drop the announcement and close B for lunch.
      b.receive(0, send(vote));
    }

    IO.println("A sees " + a.readLocal());

    // Give B the same notebook. Its promise will tell C what the morning vote chose.
    try (var b = drawing.reopen(1, notebook, names)) {
      IO.println("B voted in ballot " + b.status().accepted());
      var start = c.propose(List.of(2, 1, 0), "Shirley");
      var promise = b.receive(2, send(start));
      var vote = c.receive(1, send(promise));
      var decision = b.receive(2, send(vote));
      IO.println("Voters: " + decision.passed());

      var relay = a.receive(1, send(decision));
      var answer = c.receive(0, send(relay));
      IO.println("C learns " + answer.applied().getFirst().command());
    }
  }
}
```

```text
A sees Gale
B voted in ballot 1
Voters: [2, 1]
C learns Steve
```

<span id="why-does-a-still-see-moon" />

## Why does A still see Gale?

```mermaid
sequenceDiagram
    accTitle: Two paths through the front desk
    accDescr: The morning announcement is lost. At noon B reports its saved vote to C. C proposes Steve and B sends the decision through A.
    participant A as North office
    participant B as Front desk
    participant C as Ferry office
    A->>B: Vote for Steve
    B--xC: Steve chosen
    Note over B: Close for lunch
    C->>B: Prepare ballot 3
    B-->>C: Steve at 1
    C->>B: Vote for Steve
    B-->>A: Steve chosen
    A-->>C: Steve chosen
```

A needs the announcement to apply Steve. B's vote made Steve the
winner. B opens its own notebook again and reports Steve to C. C has
to propose Steve on the new path.

Delete `b.receive(0, send(vote))` in the morning. Now B has a promise
alone. B's last vote reads zero. C and B can choose Shirley. A learns the
winner when it relays B's announcement to C.

The [unicast peer][peer] runs on one platform thread. A call finishes
its disk write before returning any packets or applying a command.
A failed save stops that peer. Its last vote may still survive. Reopen
its store. Use `Store.file(path)` to survive a process exit.

This example hands each packet to the next desk. A transport must
authenticate the immediate sender. On timeout, ask the coordinator to
`retry()`. A missing promise needs a fresh ballot. A missing announcement
can travel the original path again. Call `propose` to try another path.

The [one-slot drawing](../paxos/ring.md) uses a fixed group of 1 to 64
desks. The command can take up to 1,024 bytes. Give the next drawing
a new group and fresh disks. To put several requests in a log,
[open two desks](./cashiers.md).

[peer]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/main/java/org/quorumkit/paxos/ring/Replica.java
