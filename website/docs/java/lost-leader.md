---
sidebar_label: Crash the leader
---

# The receipt outlives the cash register

This morning Ada gets to the shop first. She buys *Steve*. The instant
we hand her the receipt, the computer that took her order dies.

Can the other two computers tell Bo what he's about to rename?

Save this as `Crash.java` beside `Moon.java` and run
[`moon Crash.java`](./first-order.md#open-for-business). This time we use
`StateMachine.of` to hand back the new state as the result.
`submitWithPosition` adds the spot in the log where the voters recorded
the sale.

```java
import java.time.Duration;
import org.quorumkit.Codec;
import org.quorumkit.Simulation;
import org.quorumkit.StateMachine;

void main() throws InterruptedException {
  var shop = StateMachine.of("Moon", Codec.utf8(), (before, name) -> name);
  var plan = Simulation.group("moon").voters("a", "b", "c").seed(42);
  var wait = Duration.ofSeconds(2);

  try (var group = plan.open(shop)) {
    var first = group.awaitLeader();
    var ada = first.submitWithPosition("Steve");
    group.crash(first);

    var next = group.awaitLeader();
    IO.println(next.read());
    var bo = next.submitWithPosition("Shirley");

    var back = group.restart(first.localPeer());
    IO.println(back.readAtLeast(bo.position(), wait));
    IO.println(back.readAtLeast(ada.position(), wait));
  }
}
```

Look at the last two lines. We show the cashier Bo's receipt, then
Ada's. Which name do you expect to see twice?

```text
Steve
Shirley
Shirley
```

It took an election to get that first line. At least two voters wrote
down Ada's order. At least one of them lived to vote in the next election.
[Here's why that voter can insist on keeping Steve](../explanation/commit.md).

## Can I have yesterday's Moon?

The first register comes back. We give it Bo's position and ask it to
catch up. Once it can show us Shirley, it's already past Ada's order.
Asking it to catch up to Ada takes no time at all.

That's the **at least** in `readAtLeast`. To reprint Ada's receipt,
keep `ada.result()` or [save the receipt in the shop](../recipes/versioned-value.md).

| What do you want to know? | Whom do you ask? |
| --- | --- |
| What's on this computer's sign? | `readLocal()` on any replica. It can be stale. |
| Has this computer applied my order yet? | `readAtLeast(position, timeout)` on any member of the same group. It waits, then returns the state. |
| What's the name now? | `read()` on the leader. It [checks with a quorum](../reference/reads.md). |

## Move the crash one line up

Now the order goes to a closed replica. Move it back down and we know
Ada got her receipt. The expensive case is a crash **inside** the call.
The order might have committed just before the reply went missing.

`RejectedException` means the driver turned down the order. A
`NotLeaderException` is one such rejection. Look up the leader again.

An `OutcomeUnknownException` or an interrupted wait leaves you guessing.
Resist the urge to send another *Steve*. Bo has already paid for *Shirley*.
Give each order an ID and have the transition return the saved result
when it sees that ID again. The replica never retries a write for you.

## Run that election again

`Simulation` runs the replica code on one platform thread. Each wait
moves a virtual clock to the next packet or timer. Keep the seed, peer
names and calls the same to replay a run. Add
`group.trace().forEach(IO::println);` at the end of the `try` block to
see the times and routes.

Try `group.isolate(first.localPeer())` in place of `group.crash(first)`.
Replace the restart line with `group.heal();` and `var back = first;`.
Now the old leader is alive the whole time. What does `first.readLocal()`
say just before you heal the network?

Our simulated disks remember completed writes until the group closes.
Let's [put one on a real disk](./restart.md).
