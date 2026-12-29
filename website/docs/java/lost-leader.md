---
sidebar_label: 'Java: Crash the leader'
---

# The receipt outlives the cash register

This morning Ada gets to the shop first. She buys *Steve*. The instant
we hand her the receipt, the computer that took her order dies.

Can the other two computers tell Bo what he's about to rename?

[Build the Java library](./first-order.md#open-for-business) and save
this as `Crash.java` in `api/java/`. This time we use
`StateMachine.returningNewState` so each customer gets the name they bought.
`submitWithPosition` adds the spot in the log where the voters recorded
the sale.

```java
import java.time.Duration;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.raft.Simulation;

void main() throws InterruptedException {
  var moonNames =
      StateMachine.returningNewState("Moon", Codec.utf8(), (previousName, newName) -> newName);
  var crashTest = Simulation.group("moon").voters("a", "b", "c").seed(42);
  var catchUpTimeout = Duration.ofSeconds(2);

  try (var cluster = crashTest.open(moonNames)) {
    var originalLeader = cluster.awaitLeader();
    var adaReceipt = originalLeader.submitWithPosition("Steve");
    cluster.crash(originalLeader);

    // Ask the survivors about Ada's sale before taking Bo's order.
    var newLeader = cluster.awaitLeader();
    IO.println(newLeader.readWithQuorum());
    var boReceipt = newLeader.submitWithPosition("Shirley");

    // Hand the restarted cashier the newer receipt first.
    var restartedPeer = cluster.restart(originalLeader.localPeer());
    IO.println(restartedPeer.readAtLeast(boReceipt.position(), catchUpTimeout));
    IO.println(restartedPeer.readAtLeast(adaReceipt.position(), catchUpTimeout));
  }
}
```

Look at the last two lines. We show the cashier Bo's receipt, then
Ada's. Which name do you expect to see twice?

```sh
java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
  -cp build/libs/quorumkit-all.jar Crash.java
```

```text
Steve
Shirley
Shirley
```

It took an election to get that first line. At least two voters wrote
down Ada's order. At least one of them lived to vote in the next election.
[Here's why that voter can insist on keeping Steve](../raft/commit.md).

## Can I have yesterday's Moon?

The first register comes back. We give it Bo's position and ask it to
catch up. Once it can show us Shirley, it's already past Ada's order.
Asking it to catch up to Ada takes no time at all.

That's the **at least** in `readAtLeast`. To reprint Ada's receipt,
keep `adaReceipt.result()` or [save the receipt in the shop](../recipes/versioned-value.md).

| What do you want to know? | Whom do you ask? |
| --- | --- |
| What's on this computer's sign? | `readLocal()` on any replica. It can be stale. |
| Has this computer applied my order yet? | `readAtLeast(position, timeout)` on any member of the same group. It waits, then returns the state. |
| What's the name now? | `readWithQuorum()` on the leader. [Here's how the check works](../reference/reads.md). |

## Move the crash one line up

Now the order goes to a closed replica. Move it back down and we know
Ada got her receipt. The expensive case is a crash **inside** the call.
The order might have committed just before the reply went missing.
[Try that sale on both Raft and Paxos](./lost-receipt.md).

`RejectedException` means the driver turned down the order. A
`NotLeaderException` is one such rejection. Look up the leader again.

A plain `InterruptedException` withdraws a write before the replica takes
it. An `InterruptedWriteException` means the replica took the order.
The thread keeps its interrupt flag in both cases.

After `InterruptedWriteException` or `OutcomeUnknownException`, the sale
can still commit. Give each order an ID and have the transition return
[the saved receipt](./retry.md) when it sees that ID again. The replica
never retries a write for you.

## Run that election again

`Simulation` runs the replica code on one platform thread. Each wait
moves a virtual clock to the next packet or timer. Keep the seed, peer
names and calls the same to replay a run. Add
`cluster.trace().forEach(IO::println);` at the end of the `try` block to
see the times and routes.

Try `cluster.isolate(originalLeader.localPeer())` in place of
`cluster.crash(originalLeader)`. Replace the restart line with
`cluster.healNetwork();` and `var restartedPeer = originalLeader;`.
Now the old leader is alive the whole time. What does
`originalLeader.readLocal()` say just before you heal the network?

What if the same machine runs a voter in three groups? [Cut the power
once](./groups.md) and run all three elections on one clock.

Our simulated disks remember completed writes until the group closes.
Let's [put one on a real disk](./restart.md).
