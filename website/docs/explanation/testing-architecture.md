---
sidebar_label: Crash tests and simulation
---

# Pull the plug twice

The front desk at the National Goose Registry saves Alice's correction,
tells the north office and loses power. When you restart the computer,
file 1042 says Steve. The test passes.

Now move the power cut **one line up**. Steve is still on disk at the
front desk (B). The north office (A) never got the reply. Should the
test still pass? Which promise are you checking?

| Cut here | What the test has to allow |
| --- | --- |
| During the write | Recovery may find only part of the new suffix. |
| After sync, before the reply | The entry can survive without the leader knowing. |
| After the reply | The leader can count the write even if the follower is down. |

Try the middle row again. Leave the lights on and lose **only the
reply**. The leader commits Steve with help from the ferry office (C).
Once the front desk learns of the commit, it takes a snapshot and
throws away the old log.

Now unplug the ferry. The leader needs the front desk again. The last
entry the leader knows they had in common just went in the bin.

A leader that always backs up after a rejection can spend the rest of
its life asking for that entry. [Replay the failure](/compat/braft/simulation)
with `--snapshot` and watch the leader find its way forward.

Getting that particular sequence by pulling cables takes patience.
Give the test a clock you can advance and a seeded queue of events.
When something awful happens at 3:04:05, you can have 3:04:05 again.
[Try it in Java](../java/lost-leader.md) with three voters on one thread.

## What do I need for a replay?

You send me the number 42. I run the Java simulation with seed 42 and wait
for the missing reply. It turns up on time. What did we forget?

You ran the C++ snapshot scenario. It draws numbers for different
events. Even a new timer in the same program can change which packet
gets the next random delay.

Start with the [exact command and flags](/compat/braft/simulation).
Save the driver and workload revisions, the starting voter list and
the initial disks. An empty directory counts as a starting disk. Record
the seed and the sequence of client calls. Keep a trace with virtual
times, delivery order for events at the same time, dropped packets,
failed writes, crashes and restarts. Compare the first event where the
two runs differ.

## How long does the ferry occupy the link?

A sends D a snapshot of the fee book. The state takes 1 MiB. The
checked image and route add 99 bytes in [this group][ferry]. At
3 MiB/s, when is the link free for another packet?

The host rounds transmission time up to **334 virtual milliseconds**.
It passes that time to `quorumkit_raft_timeline_transmit`. Each group
has a separate link in each direction. The [clock][link] queues the
next packet behind those 334 ms. Add another 1 to 14 ms for each
packet to arrive. D can use the reverse link while A sends. The clock
checks each link again at delivery. A still waits for the install
reply before sending D the suffix.

In `chargeOnlyTheMatchingSnapshot`, all three voters apply 7 before
the leader saves its book. Only the new learner D needs the image.
The leader already knows which call carries the snapshot. The run
charges that request at the exact packet size. Raise the threshold
by a byte and the trace matches the run with the rule off. D installs
once, applies the next fee of 2 and recovers 9 after a restart.

[ferry]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/test/java/org/quorumkit/raft/SimulationTest.java
[link]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/src/raft/simulation/timeline.cpp

## Can a test find a choice nobody learned?

[Run a Paxos takeover](../paxos/takeover.md#replay-a-failure). The test reads
each saved image and keeps a list of every vote, including the votes a
later ballot replaces. If A and B saved Steve, lost replies can hide that
choice from every registrar. The test still knows who won. It checks the
next choice against Steve as soon as enough peers save their votes.

## What did we learn?

- **Run an example.** One run shows what happened to Alice's correction.
- **Simulate failures.** A seed lets us revisit a particular schedule.
- **Explore a finite model.** List every way to deliver two replies and
  crash B once. That covers the choices in this little model. Adding a
  third reply gives us a new question.
- **Check a proof.** Lean checks a statement about every history allowed
  by its assumptions. [Look for those assumptions](../raft/raft-proof-guide.md#end-to-end-proof-work)
  before applying the result to a running service.
- **Test the integration.** `./test.sh` checks the Lean proofs and runs
  the C and C++ callers. Exercise your host's real timers, transport,
  disk format and application callbacks too.
- **Try another implementation.** [Hand a store to stock braft](/compat/braft/handoff)
  and ask it to continue the log. That tests whether the two programs
  understand each other's files.

## Run three crash tests

From the repository root, run:

```sh
cmake -S tests -B build/crash
cmake --build build/crash --target driver_crash_cpp
./build/crash/driver_crash_cpp
```

Open [driver_crash_smoke.cpp][crash] beside the output. Each test
runs the C++ driver against [MemoryStorage][memory]. `driver.reset()`
throws away the replica. The `Disk` object lives through the crash.
Look at its contents before you read the retry.

### Who gets B's vote?

In `RecoverAfterVoteWriteFailure`, A asks B for a vote in term 1.
B gets an I/O error. C asks first after B restarts. Predict B's
answers to C and then to A.

| Failure in `SaveTermVote` | B finds on disk | C asks | A retries |
| --- | --- | --- | --- |
| `fail_vote` | Term 0, no vote | Yes | No |
| `fail_vote_sync` | Term 1, vote for A | No | Yes |

The test puts 99 in the reply's term field before calling `ReceiveVote`.
Both failures leave it there. The host gets an error and sends no reply.
Imagine B had already sent A a yes in the first row. Add A's and C's
self votes. [Who won the election?](../raft/elections.md)

### How much of the repair survived?

In `RecoverAfterPartialFollowerRepair`, A has two entries. B asks A
to keep `committed` at index 1 and replace `old` with `new` and `next`.
`fail_suffix_after` cuts the write after A removes `old`.

```text
0 writes    committed
1 write     committed  new
2 writes    committed  new  next
```

Try the last row. What should A apply when it opens the log? Nothing
yet. A needs to learn the commit index again. B retries the same batch
with `leader_commit = 3`. A applies all three commands in order. The
[log repair proof](../raft/crash-cuts.md) follows the same cuts.

### Which list can elect a leader?

In `RecoverVotersAfterInterruptedFinalAppend`, entry 2 requires a
majority of ABC and a majority of DEF. D sends a no-op at index 3 and
the final list DEF at index 4. Stop the write after each entry.

On restart A uses the latest configuration on disk. If it finds entry
3 at the end, both groups still vote. If it finds entry 4, DEF can
elect a leader on its own. Look at `view.configuration_index` before
D retries. That's where you can see [which list survived](../raft/voter-recovery.md).

[crash]: https://github.com/bringhurst/quorumkit/blob/master/tests/cpp/raft/driver_crash_smoke.cpp
[memory]: https://github.com/bringhurst/quorumkit/blob/master/tests/support/memory_storage.hpp

## Before shipping

Once B can catch up every time, ask how long A has to wait for it.
There's a useful check at each stage of the release:

- [Check follower catch-up times](../benchmarks.mdx) against earlier commits.
- [Sample the running replica](https://github.com/bringhurst/quorumkit/tree/master/api/cpp/examples/observability) without stalling it.
- [Unpack the SDK](../how-to/package.md) where the build tree can't help it.
