---
sidebar_label: Storage and recovery
description: Cut power while the front desk saves Alice's receipt and a second fee arrives.
---

# Which copy survives the power cut?

Alice pays for a certified copy. The front desk B starts writing a
[checkpoint](./checkpoint.md) through slot 1. Before it finishes,
the north office A sends the next fee. This copy is for *Steve*.

Let B save Steve in slot 2. Can it finish publishing the checkpoint
it started before that vote?

Try it in [the model][model]. Put Steve's vote between the file sync
and the rename. Predict what B will tell C after a restart.

```sh
cmake -S tests -B build/drawing
cmake --build build/drawing --target paxos_checkpoint
./build/drawing/paxos_checkpoint
```

```text
checkpoint states=220 transitions=520 depth=12 terminals=10 cutoffs=0 complete
```

In this model each **generation** holds the whole local record. It includes the
promise, the fee book with its cut and receipts, and the votes above the
cut. Here's how B publishes one generation:

1. Write the replacement and sync its contents.
2. Check the promise and suffix again. If either changed, throw away
   the replacement and write another one.
3. Rename the replacement. Finish syncing the directory before serving
   another request. A crash during this step can leave either version.
4. Retire the old generation. B can now recover from the new one.

## Try the wrong copy

The fourth run skips the second check for suffix votes. Read its five
steps in order:

```text
write B's checkpoint through slot 1
sync replacement
B saves Steve in slot 2
rename replacement
restart B with replacement
```

A and B have chosen Steve. C can ask B about slot 2 and hear that
nobody voted. The observer catches the missing vote at the restart.
It remembers every save at B, including the ones that a later disk
write could hide.

Try losing a promise the same way. Or retire the old generation before
the replacement has a name. Each change has its own failing run. In the
second run, C ignores the cut in B's reply and puts Bob in Alice's slot.
A can still vote in that slot. A and C make a majority.

## Could B write just the change?

B has a checkpoint through slot 1 and votes in slots 2 to 9.
A asks B to promise ballot 4.
Which of those eight votes changed? None. The driver appends one promise.
For `fees` with three voters, majority quorums and format `till/1`,
that takes 105 bytes plus a 67-byte publication. An 8 MiB till costs
exactly the same as an empty one. In [the Lean model][journal], replay
`promise 4` against the previous disk. Check the floor and all eight votes.

Now give B a vote in slot 10 while it downloads a checkpoint through
slot 9. [Save the vote first][journal-cases]. The checkpoint closes the
first nine slots. Replaying that installation keeps slot 10 and B's
latest promise.

## Does B have to write that vote twice?

Drop B's reply for slot 10. A sends the same request again. B compares
both entries, including the original ballot on a read marker. Pass that
comparison and the ballots to [`quorumkit_paxos_check_vote`][vote].
At ballot 4 B can answer from its earlier save. Raise the promise to 5
and try again. B must now refuse ballot 4. A vote for the same command
at ballot 5 needs a new save.

[The proof][vote-proof] checks all three answers against the full entry.
`Compact.accept` checks the vote. `Journal.vote` gives the list of changes
B needs to save. A retry that passes both checks has an empty list.

[Run.replay][journal-proof] covers every point in the log.
Each peer recovers the same disk from its journal as it does from the
full image. `Run.resume` lets B replace a prefix with the image it
recovered and replay the rest. Both proofs assume a store that publishes
complete batches and finishes the save before the reply. A store that
loses the last batch can still cause the same slot to go to two applicants.

<span id="which-orders-made-it-to-disk" />

## Which votes made it to disk?

B starts from generation 7 with Alice's receipt. Look at `kEight` and
`kNine` in [the batch test](https://github.com/bringhurst/quorumkit/blob/master/tests/cpp/paxos/batch.cpp).
The first 102 bytes raise B's promise to ballot 6. The next 158 bytes
carry four votes. Cut the file after the third vote. How many can B use?

```sh
cmake --build build/drawing --target paxos_batch
./build/drawing/paxos_batch
```

[Replay](https://github.com/bringhurst/quorumkit/blob/master/api/cpp/src/paxos/batch.cpp)
needs exactly the bytes the store published. If the store published
through sequence 8, pass the first 102 bytes. B recovers its promise.
If it published through 9, B needs all four votes. A short file stops
recovery. Each batch names its base, sequence, voter, group, voting
policy and application format. The length and checksum cover the whole
batch. A zero vote count means a promise.

Read the tags in order. Slot 2 fills a hole. Slot 3 runs an empty
command. Slot 4 carries a read from ballot 1. Slot 5 starts with `B`,
then a zero byte, then `ob`. Try changing the marker's origin to ballot 7
and fixing the checksum. The reader rejects a read from a future ballot.

## Where does the next batch go?

B wrote all 259 bytes and published only the promise. Its
[cursor](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/Journal/Cursor.lean)
reads `(7, 8, 102)`: base 7, sequence 8, 102 published bytes. Start the
next write at byte 102. A successful four-vote batch moves the cursor
to `(7, 9, 259)`.

What if the next batch would push the file past 128 MiB or 65,536
batches? `quorumkit_paxos_plan_save` asks for a new base. Include the
pending changes and start an empty segment. A checkpoint does the same
thing. Installing one after the four votes gives `(10, 10, 0)`.
[The proof][journal-proof] checks that every save advances one sequence.
A voter at the last sequence must stop before another save.

## What happens after 65,536 promises?

B's next save carries a hole, an empty command and a read marker.
Look for `Rotate` in [the log test](https://github.com/bringhurst/quorumkit/blob/master/tests/cpp/paxos/log.cpp).
Predict which of those slots B can recover from an empty segment.

```sh
cmake --build build/drawing --target paxos_log
./build/drawing/paxos_log
```

All three votes are in the new base. [The writer](https://github.com/bringhurst/quorumkit/blob/master/api/cpp/src/paxos/log.cpp)
starts with B's disk after the vote. `Growth` checks the usual case
with room in the segment. In group `fees` with three voters and format
`till/1`, a promise takes 105 bytes. A vote for a 64-byte command takes
182 bytes. Try an 8 MiB till and 65,535 earlier votes. Both sizes stay
the same. B also keeps the till and its checksum ready to share with
another leader.

## Which file should B trust?

Open a private directory with
[`DirectoryJournal`](https://github.com/bringhurst/quorumkit/blob/master/api/cpp/include/quorumkit/paxos/journal.hpp).
It takes the writer lock until you destroy it. Try the interrupted append
in [the directory test](https://github.com/bringhurst/quorumkit/blob/master/tests/cpp/paxos/journal.cpp).

```sh
cmake --build build/drawing --target paxos_journal
./build/drawing/paxos_journal
```

`current` names a base and the published part of one segment. It takes
67 bytes, including the cursor and checksums. To publish a vote, append
the batch and sync the segment. Extend the segment checksum with the new
bytes. Write `next`, sync it, rename it to `current` and sync the directory.
An error at any point means B has to reopen. The vote may have made it.

Suppose `current` names `base.0` and `segment.0`. For a checkpoint,
write `base.1` and an empty `segment.1`. Sync both files and the directory.
Publish `current` the same way as for a vote. Now B can delete the first
pair. The next checkpoint can use those names again.

On open, [sync the directory](https://github.com/bringhurst/quorumkit/blob/master/api/cpp/src/paxos/journal.cpp)
in case the last process died just after rename. Read `current`, check
both files and replay exactly the published bytes. A short segment or
a damaged publication stops B. Only an empty directory can start a new
voter. Keep the whole directory safe from rollback.

<span id="can-two-people-buy-slot-one" />

## Can two names win slot one?

A sent Alice a receipt for Steve. B is the only other voter with a copy. B
restarts and A goes home. C proposes Shirley for slot one. Which
file would you have to lose for that to happen?

```sh
cmake --build build/drawing --target paxos_power paxos_rollback
ctest --test-dir build/drawing --output-on-failure -R '^paxos_power$'
./build/drawing/paxos_rollback
```

```text
Published vote: Steve in 1, Shirley in 2
Rolled back: Steve and Shirley in 1
```

[Stop the writer](https://github.com/bringhurst/quorumkit/blob/master/tests/cpp/paxos/power.cpp)
after each write, sync, rename, truncation and removal. Start a fresh
voter on the same directory. On each side of the rename an independent
reader checks the promise, checkpoint and every vote. Repeat with an
I/O error at each call. A failed voter must stop. This checks process
exit and the order of the calls. A real power loss also depends on the
filesystem and drive honoring sync.

Now [restore the earlier `current`](https://github.com/bringhurst/quorumkit/blob/master/tests/cpp/paxos/rollback.cpp).
It has a good checksum. Steve's vote is still in the segment. The older
cursor ends just before that vote. B reports an empty log to C and
both vote for Shirley. Keep B offline if you cannot establish which
publication was last.

## What's in one generation?

Open [the sample disk](https://github.com/bringhurst/quorumkit/blob/master/tests/cpp/paxos/generation.cpp).
Look for `kGolden`. The receipt is `Alice` followed by a zero byte.
B saved all six bytes through slot 1. B kept its
vote for Steve in slot 2. Can you find B's promise for ballot 6?

```sh
cmake --build build/drawing --target paxos_generation
./build/drawing/paxos_generation
```

[The disk codec](https://github.com/bringhurst/quorumkit/blob/master/api/cpp/src/paxos/records.cpp)
packs one generation into one file. The first part names `PaxosDisk2`,
the group, the three quorum numbers, the peer and the application
format. Then come the generation number, promise, cut and application
bytes. Count the votes after the cut in increasing slot order. Gaps are
legal. Each vote gives a slot, ballot and tagged entry. Integers use
network byte order.

[Swap slots 4 and 9](https://github.com/bringhurst/quorumkit/blob/master/tests/cpp/paxos/journal.cpp)
and give the file a fresh checksum. B stops at slot 4. The writer always
visits that slot before slot 9.

The last 12 bytes hold the body length and the Adler-32 checksum of
the body and length. The reader checks both before allocating the till
or vote table. Try shortening the file by a byte or changing a letter
in Alice's name. A damaged generation stops recovery. An older file can
have a valid checksum and lack B's latest promise. The host must prevent
rollback and keep the authoritative name on stable storage.

Checkpoint groups give the format a name of 1 to 255 bytes. The state
takes up to 8 MiB. At cut zero the state is empty. A later cut can also
have an empty state. The slot number tells those cases apart. A full log
leaves the format name empty and the cut at zero.

[Named voting sets](./takeover.md#can-d-run-the-drawing) use `SetPaxosDisk2`
and `SetPaxosBatch1`. After the group size, write both lists of masks
in place of the two thresholds.

## Can B replace the till halfway through a copy?

C asks for the checkpoint B offered through slot 12. B sends one page,
saves a new till through slot 14 and loses the next reply. Try repeating
C's request. Which generation should it name?

```sh
cmake --build build/drawing --target paxos_transfer
./build/drawing/paxos_transfer
```

Open [the transfer test](https://github.com/bringhurst/quorumkit/blob/master/tests/cpp/paxos/transfer.cpp).
B pins the bytes at the promise. The request names B, the takeover ballot,
B's generation, the cut, the total length, the checksum and the next byte
offset. Both directions check the group, voting policy, application format
and authenticated sender. Transfer packets use `PaxosCopy1` for counts
and `SetPaxosCopy1` for named sets.

[The receiver](https://github.com/bringhurst/quorumkit/blob/master/api/cpp/src/paxos/transfer.cpp)
asks for one page of up to 64 KiB at a time. It ignores duplicates, gaps
and replies from an earlier ballot. A missing page leaves the request
unchanged. An empty till takes one empty reply. A failed final checksum
starts the copy again at byte zero.

One pin and one incoming copy cost up to 8 MiB each, plus one page and
packet buffers. B can keep using its newer state while C copies the old
one. Losing the pin on restart can force a fresh prepare. This test drives
the transfer code directly and chooses when to replace the source.

## Can C catch up without an election?

C has applied slot 1. The decision for slot 4 arrives. A is still collecting
fees. What should C ask for?

```sh
cmake --build build/drawing --target paxos_catch_up
./build/drawing/paxos_catch_up
```

In [the first drawing][gap], C calls `CatchUp(0)` to ask A for slots
2 and 3. A sends the two decisions to C. Lose slot 2 and deliver slot 3
twice. The next request asks for slot 2 alone. It releases three results:
an empty command, a read marker and Bob's fee. A has only voted for the
next request. C gets no decision for it.

Now restart C. Its votes survived. The decisions in memory are gone.
Call `CatchUp` again, even if A once heard that C had every decision.
Only a leader answers. A can send up to 256 decisions through the first
gap. A stops at the first slot it hasn't chosen in its ballot. Process
the replies and ask again after progress or a timeout. A quiet peer
can also mean a lost packet. Use a read barrier for a fresh read.

What if A has erased slot 1? A offers a checkpoint. C asks for one page
at a time. `Retry()` repeats the current page request. `CatchUp` starts
a new request and can name another peer. A shares one pinned copy among
learners. If a newer offer displaces the copy mid-transfer, start again.
A learner with a full live window must save its own applied prefix before
asking for more.

C saves the copy with its own promise and later votes. Restore the till
before applying `Step.ready`. See `InFlight()` for a decision that arrives
before the copy. C stays a follower. Taking over still needs a prepare
quorum. Both cases use the [same installation rule][installation].

## What if the last vote is on page three?

B has a checkpoint through slot 1 and another 513 votes. Only the last
vote mentions Alice. C starts a takeover. Give C the first 256 votes and
lose the second page. Now let B save the whole till through Alice's fee.
How many votes can C get from B?

```sh
cmake --build build/drawing --target paxos_pages
./build/drawing/paxos_pages
```

```text
cut=1 votes=513 pages=3 next=515
```

Open [the drawing][pages]. B pins the vote table at its promise.
C freezes a place for B in the quorum when the first page arrives.
The request for the second page says “after slot 257”. The last page
starts after slot 513. Each page names the same cut, ballot and final
slot. A gap in the log takes no space on the wire.

C needs the last vote before it can even start voting for the earlier
slots. The second observer misses that page. It accepts the write that
closes slot 1 at C and catches the first new vote. The first observer
sees the whole transfer and checks each page against B's original disk.

`Retry()` repeats the missing requests once all members of the prepare
quorum have answered. A voter can lose its pin on restart. Start a higher
ballot with `Prepare()` if the replies stop arriving. Each voter needs
room for one frozen table alongside its live votes. A first accept in
the new ballot frees the frozen table.

## What did we try?

The model has three voters, two slots, one cut and two ballots. A has
voted in both slots at ballot 1. B has applied the first. C has promised
itself ballot 3. The queue starts with A's second accept and C's prepare
for B. Deliver either first. Try B's promise reply, a copy of the till
if needed, C's local save and A's vote with C in that order. Each of
those steps can race with B's publication. B can restart once before or
after any step. A restart ends B's checkpoint attempt. Messages survive.

Every step costs one. The breadth-first search visits each complete
state once. It tries no packet loss, duplicates, timers or election
retries. Only the two arrivals at B can force a rewrite. Ordinary saves
are atomic. This model tests the publication order. Exercising a real
file system also requires failures in writes, renames and syncs.

## Will E print the same receipt?

Open five desks for certified copies. E misses every request. B saves
the fee book through slot 2, including a read marker. C saves it through
slot 1. Carol files request 1 for *Gale*. A votes for it in slot 3 and
loses every outgoing packet.

Restart everyone and let E take over. Which desk can tell E about Carol?

```sh
cmake --build build/drawing --target paxos_till
./build/drawing/paxos_till
```

```text
full 3/3 cut=0 replay=7 receipts=2
compact 3/3 cut=2 replay=5 receipts=2
full 4/2 cut=0 replay=7 receipts=2
compact 4/2 cut=2 replay=5 receipts=2
full 5/1 cut=0 replay=7 receipts=3
compact 5/1 cut=2 replay=5 receipts=3
```

[Compare both fee books][till]. Run each voting policy twice. In the first run
E replays all seven slots. The test keeps B's and C's checkpoints on the
side. In the second run B and C erase the votes their checkpoints cover.
E copies B's till through slot 2 and runs the five later slots. Compare
the receipt tables and every chosen value, including the markers.

Only A saved Carol's request. With three or four promises, E can take
over without asking A. Slot 3 becomes a no-op. With five promises,
A's one vote chose the request. E has to ask A and learns about Carol.

In every run, Alice repeats request 1 for Steve in slot 4 and gets her
original receipt. She tries the same number with a different name in
slot 5. The book refuses Shirley. Bob gets his receipt in slot 6. Slot 7 holds
a second read marker. Where does E put the next request?

E records Alice's second request in slot 8, saves the book and starts a read.
An empty vote table at E now puts the marker in slot 9.

[The observer][oracle] remembers votes across cuts. It checks the
promise against the disk at the time of the save. It also checks that
each slot under a new cut has enough votes and each new proposal starts
above every reported cut. The test rebuilds each saved receipt table
from those choices. [Hide a deciding vote][broken] or give E a promise
that omits the cut. Which check fails first?

<span id="can-bo-buy-slot-one" />

## Can Bob reuse slot one?

[Recover Alice's fee after a checkpoint][compact]. A and B have erased their
votes. C comes back with an empty till and asks B for a promise.
B sends an empty vote table. Look for `Closed()` and predict which
slot C gives Bob.

```sh
cmake --build build/drawing --target paxos_compact paxos_publication
./build/drawing/paxos_compact
./build/drawing/paxos_publication
```

C waits for the copy named in B's reply. Drop the first page. Both
`Submit` and `BeginReadBarrier` refuse new work. `Retry()` repeats the
same request. C saves the till and can now give Bob slot 2.

### Start a group

Choose a fresh group name and empty stores. Give each peer its own
number and the same checkpoint format. Give B an empty private directory
called `votes`. Keep it for every restart.

```cpp
quorumkit::paxos::DirectoryJournal disk("votes");
const quorumkit::paxos::Options options{"fees", 1, {3, 2, 2}, "till/1"};
auto b = quorumkit::paxos::Driver::Create(options, disk);
```

The format names the application state and receipt encoding. Use
`PaxosDisk2` bases, `PaxosBatch1` batches and `Paxos2` packets on every
peer in this group. The driver checks the versions and the format before
using a disk or packet. Never clear a disk to change formats. It may
hold the only copy of a vote.

### Save and restore the till

After applying through slot 1, call `b.SaveCheckpoint({1, state})` with
the exact bytes for that prefix. Include all receipts. The driver checks
that the cut advances and stays within the consecutive prefix it gave
the host. The host knows how to check the application bytes. Keep
external effects out of replay.

`SaveCheckpoint` writes the till, the current local promise and every
vote above the cut. The store must publish that generation atomically.
[Cut the power][publication] before and after replacement. On either
path discard the failed handle. Call `Driver::Reopen(options, disk)` and
restore `GetCheckpoint()` if present. Start at the initial state if
there's no checkpoint.

During takeover, `Step.restored` carries a copy that advances the local
till. Restore it first. Apply every `ready` entry in order, then send the
packets. Stop and reopen on a failed restore. A late decision can bring
the till up to date during the transfer. In that case the driver leaves
`restored` empty. A marker inside a checkpoint cannot answer a pending
read. Start a fresh read if the ticket is missing.

C needs a reachable source for the greatest cut in its first quorum.
A higher ballot cancels the download. If B vanishes or loses its pin,
call `Prepare()` to try a new quorum. Recovery can stall until a source
stays up long enough to finish the copy. A peer missing an earlier
prefix can take over this way too.

## How long can C stay away?

The ferry office closes for the winter. Alice keeps filing for
inspection tickets at the north office. The Registry charges one
dollar for odd tickets and two for even ones. Alice numbers them
from one with no gaps. Every 17th visit she asks for her first receipt
again. How much of the book must B send when the ferry runs again?

```sh
cmake -S tests -B build/winter -DCMAKE_BUILD_TYPE=Release
cmake --build build/winter --target paxos_windows
./build/winter/paxos_windows --long
```

```text
3/3 cut=196609 receipts=185048 next=196614
4/2 cut=196609 receipts=185048 next=196614
5/1 cut=196609 receipts=185048 next=196614
```

[Follow Alice][windows] through 196,613 slots. Every eight slots the
desks save the last ticket number. They can reconstruct any receipt
from that number. The balance after ticket 7 is $10. Seven tickets put
seven dollars in the fund and the three even tickets add another
three. A fund with several applicants and changing prices needs to save
[more details](../java/checkpoint.md).

C missed three [windows](./takeover.md#how-much-space-can-one-vote-cost) of
65,536 slots. C starts a takeover and loses A halfway through the copy.
B closes one more slot. Restart all five disks. C starts a new ballot,
ignores A's old reply and copies B's till. C can now replay the last
four commands and issue Alice her first receipt again in slot 196,614.

The test keeps every command and receipt. It checks votes on disk and
compares each applied command with that history. Try dropping `--long`
for the 197-slot run in the regular test suite.

[Try the Java fee book](../java/checkpoint.md). What has to survive
when two people can both file request 7?

[vote]: https://github.com/bringhurst/quorumkit/blob/master/api/c/include/quorumkit/paxos.h
[vote-proof]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Native.lean
[journal]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/Journal.lean
[journal-cases]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Journal.lean
[journal-proof]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Journal.lean
[windows]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/paxos/windows.cpp
[gap]: https://github.com/bringhurst/quorumkit/blob/master/tests/cpp/paxos/catch_up.cpp
[installation]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Compaction.lean
[pages]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/paxos/pages.cpp
[oracle]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/paxos/oracle.hpp
[broken]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/paxos/oracle_test.cpp
[compact]: https://github.com/bringhurst/quorumkit/blob/master/tests/cpp/paxos/compact.cpp
[publication]: https://github.com/bringhurst/quorumkit/blob/master/tests/cpp/paxos/publication.cpp
[model]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/paxos/checkpoint.cpp
[till]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/paxos/till.cpp
