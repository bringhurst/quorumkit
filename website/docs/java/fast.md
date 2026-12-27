---
sidebar_label: 'Java: Race two fast proposals'
---

# Did Ada win before the lights went out?

Ada asks all five cashiers to put *Steve* on the Moon. Bo asks for
*Shirley*. Each cashier votes for the first name that arrives. Four
matching votes settle this drawing.

A, C, D and E hear Steve first. B hears Shirley. Then the power goes
out at A. Lose every packet carrying a vote. Leave D and E unplugged.

Bo is first in line when A reopens. A can reach B and C. Can Bo take
home a receipt for Shirley?

Save this as `Race.java` in `api/java/`. Use the
[same tools](./first-order.md#open-for-business) as before.

```sh
./gradlew build
java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
    -cp build/libs/quorumkit-all.jar Race.java
```

```java
import java.io.IOException;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.paxos.Step;
import org.quorumkit.paxos.Store;
import org.quorumkit.paxos.fast.FastPaxos;

byte[] to(Step<String, String> step, int peer) {
  return step.outgoing().stream()
      .filter(packet -> packet.to() == peer)
      .findFirst()
      .orElseThrow()
      .bytes();
}

void main() throws IOException {
  var drawing = new FastPaxos("moon", 5, 3, 3, 4);
  var names = StateMachine.returningNewState("Moon", Codec.utf8(), (before, name) -> name);
  var notebook = Store.memory();

  try (var b = drawing.create(1, Store.memory(), names);
      var c = drawing.create(2, Store.memory(), names)) {
    try (var a = drawing.create(0, notebook, names);
        var d = drawing.create(3, Store.memory(), names);
        var e = drawing.create(4, Store.memory(), names)) {
      var ask = a.openFast();
      a.receive(1, to(b.receive(0, to(ask, 1)), 0));
      var invite = a.receive(2, to(c.receive(0, to(ask, 2)), 0));
      b.receive(0, to(invite, 1));
      c.receive(0, to(invite, 2));
      d.receive(0, to(invite, 3));
      e.receive(0, to(invite, 4));

      long round = a.status().open();
      IO.println("Open round " + round);
      a.propose(round, "Steve");
      b.propose(round, "Shirley");
      c.propose(round, "Steve");
      d.propose(round, "Steve");
      e.propose(round, "Steve");
      IO.println("A sees " + a.readLocal());
    }

    try (var a = drawing.reopen(0, notebook, names)) {
      var ask = a.recover("Shirley");
      a.receive(1, to(b.receive(0, to(ask, 1)), 0));
      var fixed = a.receive(2, to(c.receive(0, to(ask, 2)), 0));
      IO.println("A voted again in round " + a.status().accepted());

      a.receive(1, to(b.receive(0, to(fixed, 1)), 0));
      var sale = a.receive(2, to(c.receive(0, to(fixed, 2)), 0));
      IO.println("Winner: " + sale.applied().getFirst().command());
    }
  }
}
```

```text
Open round 1
A sees Moon
A voted again in round 2
Winner: Steve
```

## Where did the fourth vote go?

E saved it before the power cut. A saw just its own vote. Its local
sign still said Moon. On restart A found two votes for Steve and one
for Shirley in the three promises. D and E could have brought Steve
up to four. A had to propose Steve in round two. That classic round
needs three votes. ABC can finish it on their own.

Delete `c.propose(round, "Steve")`. Now C reports an empty notebook.
Even with both missing votes, each name could have reached only three.
Run the program again. Bo gets Shirley.

## Run a drawing

The numbers after the group name give the voter count, promises per
prepare, classic votes and fast votes. See [the quorum rules](../paxos/fast.md).
Give each drawing a new name and each voter its own disk. Use
`Store.file(path)` to survive a process exit.

Drive each [voter][replica] on one platform thread. Authenticate each
packet's sender. Route each customer proposal to the right drawing
and round. A voter can miss a proposal that arrives ahead of its
invitation. Repeat the same proposal after the invitation arrives.

The example drops packets on purpose. In a working shop, send the
packets from every step and check `applied()` for the winning order.
Match the customer's request before printing a receipt. A failed save
stops the voter. Its last vote can still be on disk. Reopen the store
and make printing safe to repeat.

`retry()` can send a vote or invitation again. A split vote can leave
both customers waiting. Call `recover` with a customer order to start a
classic round. If a timeout expires first, the winner is still unknown
to the caller.

[replica]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/main/java/org/quorumkit/paxos/fast/Replica.java
