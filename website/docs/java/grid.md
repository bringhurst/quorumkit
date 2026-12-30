---
sidebar_label: 'Java: Flexible quorums'
description: Unplug two of the three power cords before and after opening a ballot on six desks.
---

# Which desks have to answer?

Alice needs to correct file 1042. The ledger still lists Dave as a
goose. Put A, B and C upstairs. Put D, E and F downstairs. A and D
share a power cord. So do B and E, and C and F.

B opens a ballot with promises from one whole floor. A pair on the
same cord can choose a correction. Leave only BE plugged in. Can B
record Steve? When B closes and CF comes back, can C start a ballot
for Bob's next correction?

[Build the Java library](./correction.md#getting-started) and save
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
  var group = new VotingSets("ledger", 6, floors, cords).withCheckpoints("names/1");
  var names =
      StateMachine.returningCustomResult(
              "Dave", Codec.utf8(), (before, name) -> new Transition<>(name, before))
          .snapshotsWith("names/1", Codec.utf8());

  try (var ledger = new Simulation<>(group, 42, names)) {
    ledger.prepare(1);
    ledger.drain();

    // Cut two cords after prepare. B and E can still finish the first slot.
    ledger.isolate(0);
    ledger.isolate(3);
    ledger.isolate(2);
    ledger.isolate(5);

    ledger.submit(1, "Steve");
    ledger.drain();
    IO.println("B recorded: " + ledger.applied(1).getFirst().command());
    ledger.saveCheckpoint(4);
    ledger.crash(1);

    // Restore CF. With B down and AD disconnected, neither floor can promise.
    ledger.healNetwork();
    ledger.isolate(0);
    ledger.isolate(3);
    ledger.prepare(2);
    ledger.drain();
    IO.println("C waits: " + ledger.status(2).phase());

    // D completes the lower floor. Only E has a checkpoint with Steve.
    ledger.healNetwork();
    ledger.retry(2);
    ledger.drain();
    IO.println("C restored through slot " + ledger.status(2).cut());
    ledger.submit(2, "Shirley");
    ledger.drain();
    IO.println("Bob replaced: " + ledger.applied(2).getFirst().result());
  }
}
```

```sh
java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
  -cp build/libs/quorumkit-all.jar Grid.java
```

```text
B recorded: Steve
C waits: PREPARING
C restored through slot 1
Bob replaced: Steve
```

Alice has her correction. C has three replies and a whole column.
Why is C still waiting? Count the missing desks on each floor.

Plug AD back in. Now DEF can promise. E has erased
the vote for Steve. Its [checkpoint](./checkpoint.md) tells C what
happened in slot one.

Try replacing AD with AB in `cords`. The constructor rejects it. DEF
could take over without hearing from anyone who chose Steve.
[Check all 64 outages](../paxos/grid.md)
or [run the drawing in C++](../paxos/takeover.md#can-d-run-the-drawing).

<span id="give-each-peer-the-same-shop" />

## Give each desk the same voting sets

`VotingSets` and `Paxos.majority` both give you a `PaxosGroup`. Pass
either to the simulator or open [a live client](./cashiers.md). Give
each policy its own new group and disks. Reopen with the same policy.
Every disk, vote and checkpoint page names the sets. A voter checks
both lists before using the message.

`voters(0, 3)` gives you the mask `9`. Peer 63 uses the high bit of a
`long`. Name 1 to 64 minimal sets for each phase. Java sorts them in
unsigned order for the [native driver](../paxos/takeover.md#can-d-run-the-drawing).
The driver saves the proposer's vote even when another pair chooses
the correction. Keep its disk online. Progress also needs a stable proposer,
packet delivery and access to any checkpoint it needs to copy.
