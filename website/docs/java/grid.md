---
sidebar_label: 'Java: Flexible quorums'
description: Try the same outage before and after a ballot opens in a six-cashier Paxos shop.
---

# Which cashiers have to answer?

Put A, B and C upstairs. Put D, E and F downstairs. A and D share a
power cord. So do B and E, and C and F.

The shop asks one whole floor for promises before opening a ballot.
Once it's open, a pair on the same cord can choose an order. B opens
the shop. Now pull the plug on AD. Can B still take Ada's dollar?
What happens if B has to leave and C wants to open a new ballot?

[Build the Java library](./first-order.md#open-for-business) and save
this as `Grid.java` in `api/java/`.

```java
import static org.quorumkit.paxos.VotingSets.voters;

import java.io.IOException;
import java.util.List;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.machine.Transition;
import org.quorumkit.paxos.Simulation;
import org.quorumkit.paxos.VotingSets;

void main() throws IOException {
  var floors = List.of(voters(0, 1, 2), voters(3, 4, 5));
  var cords = List.of(voters(0, 3), voters(1, 4), voters(2, 5));
  var group = new VotingSets("moon", 6, floors, cords).withCheckpoints("names/1");
  var names =
      StateMachine.returningCustomResult(
              "Moon", Codec.utf8(), (before, name) -> new Transition<>(name, before))
          .snapshotsWith(Codec.utf8());

  try (var shop = new Simulation<>(group, 42, names)) {
    shop.prepare(1);
    shop.drain();

    shop.isolate(0);
    shop.isolate(3);
    shop.isolate(2);
    shop.isolate(5);
    shop.submit(1, "Steve");
    shop.drain();
    IO.println("B sold: " + shop.applied(1).getFirst().command());
    shop.saveCheckpoint(4);
    shop.crash(1);

    shop.healNetwork();
    shop.isolate(0);
    shop.isolate(3);
    shop.prepare(2);
    shop.drain();
    IO.println("C waits: " + shop.status(2).phase());

    shop.healNetwork();
    shop.retry(2);
    shop.drain();
    IO.println("C restored through slot " + shop.status(2).cut());
    shop.submit(2, "Shirley");
    shop.drain();
    IO.println("Bo replaced: " + shop.applied(2).getFirst().result());
  }
}
```

```sh
java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
  -cp build/libs/quorumkit-all.jar Grid.java
```

```text
B sold: Steve
C waits: PREPARING
C restored through slot 1
Bo replaced: Steve
```

We unplugged CF during the sale too. Only B and E could answer. When
CF comes back, C has a working pair and three cashiers online. Neither
floor can answer. Plug AD back in. Now DEF can promise. E has erased
the vote for Steve. Its [checkpoint](./checkpoint.md) tells C what
happened in slot one.

Try replacing AD with AB in `cords`. The constructor rejects it. DEF
could take over without hearing from anyone who chose the order.
[Check all 64 outages](../paxos/grid.md)
or [run the drawing in C++](../paxos/shop.md#can-d-run-the-drawing).

## Give each peer the same shop

`VotingSets` and `Paxos.majority` both give you a `PaxosGroup`. Pass
either to the simulator or open [a live cashier](./cashiers.md). Give
each policy its own new group and disks. Reopen with the same policy.
Every disk, vote and checkpoint page names the sets. A voter checks
both lists before using the message.

`voters(0, 3)` gives you the mask `9`. Peer 63 uses the high bit of a
`long`. Name 1 to 64 minimal sets for each phase. Java sorts them in
unsigned order for the [native driver](../paxos/shop.md#can-d-run-the-drawing).
The driver saves the proposer's vote even when another pair chooses
the order. Keep its disk online. Progress also needs a stable proposer,
packet delivery and access to any checkpoint it needs to copy.
