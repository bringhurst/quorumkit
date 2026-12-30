---
sidebar_label: 'Java: Crash the leader'
---

# Which name will Alice's receipt bring back?

The National Goose Registry lists the inspector, Dave, as goose 1042.
Alice corrects the name to Steve. As soon as the front desk hands her a
receipt, the lights go out.

Bob has a second correction to file. Can the two remaining computers
tell him which name he's about to replace?

[Build the Java library](./correction.md#getting-started) and save
this as `Crash.java` in `api/java/`. Here `StateMachine.returningNewState`
puts the **new** name on the receipt. `submitWithPosition` adds the
entry's position in the log.

```java
import java.time.Duration;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.raft.Simulation;

void main() throws InterruptedException {
  var names =
      StateMachine.returningNewState("Dave", Codec.utf8(), (previousName, newName) -> newName);
  var crashTest = Simulation.group("registry").voters("a", "b", "c").seed(42);
  var catchUpTimeout = Duration.ofSeconds(2);

  try (var cluster = crashTest.open(names)) {
    var originalLeader = cluster.awaitLeader();
    var alice = originalLeader.submitWithPosition("Steve");
    cluster.crash(originalLeader);

    // Ask before Bob's edit so we can see what survived the election.
    var newLeader = cluster.awaitLeader();
    IO.println(newLeader.readWithQuorum());
    var bob = newLeader.submitWithPosition("Shirley");

    // Make the front desk catch up to Bob before Alice presents her receipt.
    var restartedPeer = cluster.restart(originalLeader.localPeer());
    IO.println(restartedPeer.readAtLeast(bob.position(), catchUpTimeout));
    IO.println(restartedPeer.readAtLeast(alice.position(), catchUpTimeout));
  }
}
```

Look at the last two lines. Bob goes first. Which name do you expect
to see twice?

```sh
java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
  -cp build/libs/quorumkit-all.jar Crash.java
```

```text
Steve
Shirley
Shirley
```

The first line took an election. At least two voters saved Steve. At
least one of them voted in the next election. Follow [the correction at
index 7](../raft/commit.md) in a longer log to see why the winner had
to keep Steve.

<span id="can-i-have-yesterdays-moon" />

## Can I have yesterday's name?

By the time the front desk can show Bob his change to Shirley, it has
already applied Alice's correction. Her receipt asks it to wait for a
position it passed on the way to Bob's.

That's the **at least** in `readAtLeast`. To reprint the receipt that
says Steve, keep `alice.result()` or [save the receipt with the file](../recipes/versioned-value.md).

| What do you want to know? | Whom do you ask? |
| --- | --- |
| What's on this computer's sign? | `readLocal()` on any replica. It can be stale. |
| Has this computer applied my edit yet? | `readAtLeast(position, timeout)` on any member of the same group. It waits, then returns the state. |
| What's the name now? | `readWithQuorum()` on the leader. [Here's how the check works](../reference/reads.md). |

## Move the crash one line up

Now Alice tries to write to a closed replica. Move the crash back down
and we know she got her receipt. What if the lights went out **inside**
the call? The edit might have committed just before the reply went
missing. [Lose a receipt with both Raft and Paxos](./lost-receipt.md).

`RejectedException` means the driver turned down the command. A
`NotLeaderException` is one such rejection. Look up the leader again.

A plain `InterruptedException` withdraws a write before the replica takes
it. An `InterruptedWriteException` means the replica took the command.
The thread keeps its interrupt flag in both cases.

After `InterruptedWriteException` or `OutcomeUnknownException`, the write
can still commit. Give each request an ID and have the transition return
[the saved result](./retry.md) when it sees that ID again. The replica
never retries a write for you.

## Run that election again

`Simulation` runs the replica code on one platform thread. Each wait
moves the [native clock](https://github.com/bringhurst/quorumkit/blob/master/api/c/include/quorumkit/raft/timeline.h)
to the next packet or timer. Events due at the same millisecond run in
the order you scheduled them.

To replay an earlier Java run, use the same driver rules, seed, voter
order, calls and faults. The clock uses the same packet delays as the
Java queue it replaced. Add `cluster.trace().forEach(IO::println);` at
the end of the `try` block. Compare the times and routes line by line.
Keep the commands too. The trace leaves out their bytes.

Try `cluster.isolate(originalLeader.localPeer())` in place of
`cluster.crash(originalLeader)`. Replace the restart line with
`cluster.healNetwork();` and `var restartedPeer = originalLeader;`.
Now the old leader is alive the whole time. What does
`originalLeader.readLocal()` say just before you heal the network?

What if the same machine runs a voter in three groups? [Cut the power
once](./groups.md) and run all three elections on one clock.

Our simulated disks remember completed writes until the group closes.
Let's [put one on a real disk](./restart.md).
