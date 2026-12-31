---
sidebar_label: Checkpoints and recovery
---

# When can B erase a vote?

Alice pays for a certified copy. The north office A and the front desk
B record her fee in [slot 1](./log.md). B saves the fee book and erases
the vote. When the ferry office C reopens, B reports no vote in slot 1.

Bob is waiting to pay. Can C give him slot 1?

Open [the checkpoint rule][checkpoint]. B saves one more number with
the book. The **cut** is the last slot the book has applied. B reports
that number with its promise and refuses every accept through the cut.
C needs the book through slot 1 before it can take Bob's fee.

Run `lake build HistoryTests.Takeover`. The [last few checks][takeover]
use the previous page's two corrections. The list of receipts after
slot 1 is empty. The no-op took a slot. The empty command in slot 2
earns a receipt. Try installing the first checkpoint after the second.
Which receipt survives?

In [the proof][checkpoint-proof], `Published` ties the saved state to a
learner's consecutive prefix. `same_cut` says two copies at one cut give
the same state. `resume` identifies the chosen commands to run between cuts.
This assumes one group, one application format and deterministic replay,
including the receipt table.

Now let B promise a higher ballot or vote in slot 2 during the transfer.
`trim.install` uses B's disk when the transfer finishes. B keeps its own
promise and every vote above the new cut. `trim.prepare` and `trim.accept`
compare the result of the next request with a disk that kept every vote.

This Lean model assumes that the whole replacement survives together.
[Try a power cut in C++](./power.md#can-bob-reuse-slot-one) during that
save. See [Paxos Made Moderately Complex, §4.2][collection] for the
slot rule and [Paxos Made Live, §5.5][snapshots] for the timing of a
snapshot.

## What if the promise beats the checkpoint?

Try five peers. Let A, B and C vote for Alice. E takes over with replies
from C, D and E. Predict C's answer if the checkpoint finishes just
before C saves its promise. Now reverse those two saves.

```sh
lake build HistoryTests.Recovery
```

1. **Checkpoint first.** C reports the cut. E must catch up through
   that slot before proposing anything. C can send the book separately.
2. **Promise first.** C reports a vote. Even if the packet spends a week
   in the network, E sees the vote as it stood at the promise.

[Change the counts][recovery-test] to four promises and two votes,
then five promises and one vote. B and A take C's place. In each run,
`unsafeChoice` ignores the cut and proposes Bob in Alice's slot.

Look at `intersect` in [the recovery proof][recovery-proof]. The common
voter reports a checkpoint covering Alice's fee or a vote at least as
recent as the one that chose it. A checkpoint through that slot already
includes her fee. For each higher slot, `selection` shows that E sees exactly the
votes it would have used with full notebooks.

[The takeover rule][recovery] checks E's own cut and promise too.
A higher promise ends E's turn, even if the last page of the book
arrives a moment later. E needs a reachable source for the greatest
cut it still lacks. If a source goes away, try another copy or start a
higher ballot. Leave new requests waiting until recovery succeeds.

## Which copy should C fetch?

A and B record Alice's fee in slot 1 and Bob's in slot 2. C takes over with all
three promises. B answers first. Its checkpoint covers both fees.
A answers last. Its checkpoint covers Alice. Which peer does C ask?

From the repository root, run [FetchGreatest][compact-test]:

```sh
cmake -S tests -B build/drawing
cmake --build build/drawing --target paxos_compact
./build/drawing/paxos_compact
```

C lists
the cuts in peer order: `[1, 2, 0]`. [Lean][native] picks row 1, so C
asks B for the book. Give A both receipts too. The cuts are now
`[2, 2, 0]`. C asks A. Either copy works by `same_cut`.

The [proof][recovery-proof] of `offers.checkpoint_source` shows why
C can use the first row with the greatest cut. The result is a row
index. In a quorum of B and C, row 0 belongs to B.

Try `CatchUpDuringPrepare` in the same test. This time C saves Alice's
receipt while it waits for B's promise. C now has every receipt B
offers. `quorumkit_paxos_checkpoint_source` returns the row count.
C can skip the download.

## Which book did the worker copy?

A worker pins the checkpoint at slot 1. A saves another checkpoint
and closes. The worker can still [recover Bob's original result](../java/checkpoint.md#what-does-bob-get-on-a-retry)
from the first copy. Allow space for both books while a worker holds a pin.

Call `Driver::PinCheckpoint` between steps, after applying all delivered
commands. A full-log group refuses. A checkpoint group returns an empty
optional until its saved cut reaches the requested slot. The worker
can call `CheckpointCopy::Encode` without holding the driver or journal.
Give the worker a unique instance name for this group lifetime and the
first slot whose results the application still promises to callers.
The range includes both that slot and the cut. Check the application
state and saved results before counting the copy as a recovery point.

Version 1 starts with `QKPC` and the byte 1. The instance, policy and
format each start with a four-byte length. Use 1 to 128 lowercase ASCII
letters, digits, hyphens or underscores for the instance. The policy
starts with tag 1 for counts or 2 for named sets. It contains the
group name with a four-byte length, group size and the prepare and
accept rules. Each rule is one count or a four-byte length in masks
followed by the ordered masks. The cut and first covered slot come
next, then a four-byte state length and up to 8 MiB of state. The last
field holds the Adler-32 checksum of all preceding bytes. All integers
use eight bytes in network order unless a different width appears above.

A checksum detects accidental damage. The operator protects the copy
and its enrollment against replacement. A normal restart needs this
voter's latest journal, including the promise and votes above the cut.
Keep this application record out of the journal.

## What if every voter erases the vote?

Run `lake build HistoryTests.Compaction`. In [this run][erased],
all five voters choose Alice. B sends its next promise just before saving
the book. Everybody else saves the book first. B restarts. How many
copies of the vote can A find in its new prepare quorum?

Look at `frozen`. B's promise still carries Alice's vote. All five disks
have erased it. A's own checkpoint closes slot 1. A can offer slot 2
to Bob. The last check recovers Alice's receipt from the proof of what
happened in slot 1. Run the same story with three, four and five promises.

[The compact model][compact-events] keeps a second notebook for the
proof. Each disk save must pass the checks on the compact disk. A
proposal uses the votes above each sender's cut at the time of the
promise. The second notebook records the corresponding full history.

Follow `Run.refines` in [the proof][refinement]. A checkpoint leaves
the full notebook alone. Each promise and vote must also pass the
full notebook's rules. The proof checks that the remaining suffix and
promise match after each step. `Event.frozen` protects a promise already
in flight. `Run.prefix_agreement` applies the original log theorem to
the resulting deliveries.

[Cut the power](./power.md) and see which copy survives on disk.

[takeover]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Takeover.lean
[checkpoint]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/Checkpoint.lean
[checkpoint-proof]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Checkpoint.lean
[recovery]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/Recovery.lean
[recovery-proof]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Recovery.lean
[recovery-test]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Recovery.lean
[compact-test]: https://github.com/bringhurst/quorumkit/blob/master/tests/cpp/paxos/compact.cpp
[native]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/Native.lean
[erased]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Compaction.lean
[compact-events]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Compaction.lean
[refinement]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Refinement.lean
[collection]: https://www.cs.cornell.edu/courses/cs7412/2011sp/paxos.pdf
[snapshots]: https://research.google.com/archive/paxos_made_live.pdf
