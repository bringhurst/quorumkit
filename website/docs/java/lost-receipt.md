---
sidebar_label: 'Java: Lose a receipt'
description: Lose a correction receipt on Raft and Multi-Paxos and see what the next leader recovers.
---

# The receipt that never left the desk

File 1042 lists Dave as a goose. Alice corrects the name to *Steve*.
The lights go out **before she gets her receipt**. Bob arrives with a
second correction, *Shirley*. His receipt will show the previous name.
Will it say Dave or Steve?

Start each run at Dave. In Raft, the program has Alice's answer when
the leader stops. With Multi-Paxos the power fails a step earlier.
The second vote has reached disk. The desk that took the request has
yet to hear about it.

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
  var file =
      StateMachine.returningCustomResult(
          "Dave", Codec.utf8(), (previousName, newName) -> new Transition<>(newName, previousName));
  var raft = org.quorumkit.raft.Simulation.group("registry").voters("a", "b", "c").seed(42);

  try (var cluster = raft.open(file)) {
    var leader = cluster.awaitLeader();
    // The application gets the answer. Alice never does.
    leader.submit("Steve");
    cluster.crash(leader);

    var next = cluster.awaitLeader();
    IO.println("Raft: " + next.submit("Shirley"));
  }

  var paxos = Paxos.majority("registry", 3);
  try (var cluster = new Simulation<>(paxos, 42, file)) {
    cluster.prepare(0);
    cluster.drain();
    cluster.submit(0, "Steve");
    // Deliver one accept. Keep the reply in flight until after the crash.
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
which name to propose in slot 1. It can take the next correction in slot 2.
`drain` delivers all the packets and the replies they produce. The two
survivors print their receipts in slot order.

## Move the power cut

Remove `cluster.deliverNext()`. Peer 0 wrote down Steve. Both packets
it sent are still in flight. A crash leaves them there. Does your answer
change if you call `cluster.dropNext()` twice before the crash?

Try other seeds. Log `cluster.trace()` to see the packet order. A seed
replays the same driver, workload and initial disks. The two protocols
run different schedules.

For a second experiment change the group to `new Paxos("registry", 5, 4, 2)`.
After the first `drain`, isolate peers 2, 3 and 4. The first desk
can still record a correction with peer 1. How many peers must reconnect to
elect a replacement? [Count the promises](../protocols/quorums.md#one-drawing).

What if a fee comes out of the Registry fund and Alice never gets the
receipt? [Give her a request number](./retry.md) and try again.
