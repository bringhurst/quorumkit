---
sidebar_label: 'Java: Race two fast proposals'
---

# Which caption won before the lights went out?

Gale is on the cover of last year's annual report. Alice proposes
*Steve* for this year. Bob proposes *Shirley*. Five desks each vote
for the first proposal they hear. Four matching votes settle it.

A, C, D and E hear Steve first. B hears Shirley. Lose every packet
carrying a vote. Cut power to A, D and E.

Bob is first in line when the north office A reopens. A can reach
only B and C. Which name does A see before the crash? Which name
can it put on Bob's receipt?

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
  var drawing = new FastPaxos("book", 5, 3, 3, 4);
  var names = StateMachine.returningNewState("Gale", Codec.utf8(), (before, name) -> name);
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

      // Deliver the first proposal at each desk. Discard all five sets of vote reports.
      long round = a.status().open();
      IO.println("Open round " + round);
      a.propose(round, "Steve");
      b.propose(round, "Shirley");
      c.propose(round, "Steve");
      d.propose(round, "Steve");
      e.propose(round, "Steve");
      IO.println("A sees " + a.readLocal());
    }

    // Reopen A with its old notebook. Leave D and E offline.
    try (var a = drawing.reopen(0, notebook, names)) {
      var ask = a.recover("Shirley");
      a.receive(1, to(b.receive(0, to(ask, 1)), 0));

      // Two votes for Steve plus the two missing desks could make four.
      var fixed = a.receive(2, to(c.receive(0, to(ask, 2)), 0));
      IO.println("A voted again in round " + a.status().accepted());

      a.receive(1, to(b.receive(0, to(fixed, 1)), 0));
      var result = a.receive(2, to(c.receive(0, to(fixed, 2)), 0));
      IO.println("Winner: " + result.applied().getFirst().command());
    }
  }
}
```

```text
Open round 1
A sees Gale
A voted again in round 2
Winner: Steve
```

## Where did the fourth vote go?

E saved it before the power cut. A saw just its own vote. Its local
copy still said Gale. On restart A found two votes for Steve and one
for Shirley in the three promises. D and E could have brought Steve
up to four. A had to propose Steve in round two. That classic round
needs three votes. ABC can finish it on their own.

Delete `c.propose(round, "Steve")`. Now C reports a promise and no vote.
Even with both missing votes, each name could have reached only three.
Run the program again. Bob gets Shirley.

## Run a drawing

The numbers after the group name give the voter count, promises per
prepare, classic votes and fast votes. See [the quorum rules](../paxos/fast.md).
Give each drawing a new name and each voter its own disk. Use
`Store.file(path)` to survive a process exit.

Drive each [voter][replica] on one platform thread. Authenticate each
packet's sender. Route each proposal to the right drawing
and round. A voter can miss a proposal that arrives ahead of its
invitation. Repeat the same proposal after the invitation arrives.

The example drops packets on purpose. In a live group, send the
packets from every step and check `applied()` for the winning proposal.
Match the applicant's request before printing a receipt. A failed save
stops the voter. Its last vote can still be on disk. Reopen the store
and make printing safe to repeat.

`retry()` can send a vote or invitation again. A split vote can leave
both applicants waiting. Call `recover` with a proposal to start a
classic round. If a timeout expires first, the winner is still unknown
to the caller.

[Try the same two names on a ring](./ring.md). This time one desk
has the last vote on both paths.

[replica]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/main/java/org/quorumkit/paxos/fast/Replica.java
