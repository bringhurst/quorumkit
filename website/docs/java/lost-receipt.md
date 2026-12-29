---
sidebar_label: 'Java: Lose a receipt'
description: Lose Ada's receipt on Raft and Multi-Paxos and see how each new leader recovers her order.
---

# The sale nobody saw

Ada pays to rename the Moon *Steve*. This time let's cut the power
**before Ada gets the receipt**. Bo walks in with another dollar. He
wants to rename it *Shirley*. What name belongs on Bo's receipt?

Use the same shop twice. Each order changes the sign and returns the
previous name. First we'll lose the Raft leader after the shop has the
result and before it can hand it to Ada. Then we'll use Multi-Paxos to
cut the power one step earlier. The second vote has reached disk. Even
the cashier taking the order hasn't heard about it yet.

[Build the Java library](./first-order.md#open-for-business) and save
this as `Receipt.java` in `api/java/`.

```java
import java.io.IOException;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.machine.Transition;
import org.quorumkit.paxos.Paxos;
import org.quorumkit.paxos.Simulation;

void main() throws IOException, InterruptedException {
  var shop =
      StateMachine.returningCustomResult(
          "Moon", Codec.utf8(), (previousName, newName) -> new Transition<>(newName, previousName));
  var raft = org.quorumkit.raft.Simulation.group("moon").voters("a", "b", "c").seed(42);

  try (var cluster = raft.open(shop)) {
    var cashier = cluster.awaitLeader();
    cashier.submit("Steve");
    cluster.crash(cashier);

    var next = cluster.awaitLeader();
    IO.println("Raft: " + next.submit("Shirley"));
  }

  var paxos = Paxos.majority("moon", 3);
  try (var cluster = new Simulation<>(paxos, 42, shop)) {
    cluster.prepare(0);
    cluster.drain();
    cluster.submit(0, "Steve");
    cluster.deliverNext();
    IO.println("Receipts at peer 0: " + cluster.applied(0).size());
    cluster.crash(0);

    cluster.prepare(2);
    cluster.drain();
    cluster.submit(2, "Shirley");
    cluster.drain();
    IO.println("Paxos: " + cluster.applied(2).getLast().result());
  }
}
```

```sh
java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
  -cp build/libs/quorumkit-all.jar Receipt.java
```

```text
Raft: Steve
Receipts at peer 0: 0
Paxos: Steve
```

## Why can peer 2 take over?

In Raft, the next leader needs the votes of both survivors. At least
one has Steve. That voter checks the candidate's log before giving it
a vote. [Follow the election](../raft/commit.md).

In Paxos, peer 0 saved its vote before `submit` returned. `deliverNext`
ran one accept at peer 1 or peer 2. Both copies now exist. The reply
is still on its way to peer 0.

Peer 2 starts a new ballot. Its own notebook and peer 1's tell it
which name to propose in slot 1. It can take the next order in slot 2.
`drain` delivers all the packets and the replies they produce. The two
survivors print their receipts in slot order.

## Move the power cut

Remove `cluster.deliverNext()`. Peer 0 wrote down Steve. Both packets
it sent are still in flight. A crash leaves them there. Does your answer
change if you call `cluster.dropNext()` twice before the crash?

Try other seeds. Log `cluster.trace()` to see the packet order. A seed
replays the same driver, workload and initial disks. The two protocols
run different schedules.

For a second experiment change the group to `new Paxos("moon", 5, 4, 2)`.
After the first `drain`, isolate peers 2, 3 and 4. The original cashier
can still sell a name with peer 1. How many peers must reconnect to
elect a replacement? [Count the promises](../protocols/quorums.md#one-drawing).

What if Ada asks again after Bo pays? [Give each customer an order
number](./retry.md) and see which balance goes on Ada's receipt.
