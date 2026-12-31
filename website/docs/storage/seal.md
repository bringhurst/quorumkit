---
sidebar_label: The last disk to answer
description: Lose two disks and follow the last receipt across a segment seal and restart.
---

# Can C close the book on its own?

Alice has the sixth receipt. The north office and the front desk,
A and B, have saved Bob's fee at index 6, the seventh record. At the
ferry office it sits in C's memory. Both links to shore fail.

Only C can report a length. The ferry still has power. Would you
give Bob a receipt?

A segment has one writer and a fixed list of copies. A **seal** fixes
the final list of records. The metadata group can use C's report to
seal the segment. C needs the group's decision before it can use the
new length. See [Windows Azure Storage](https://sigops.org/sosp/sosp11/current/2011-Cascais/printable/11-calder.pdf),
§§4.1–4.3, for the stream manager and extent replicas.

## Move the crash

Start the segment at offset 24. Try losing C's queue on restart, then
letting C drain its queue at the seal, then saving the record before
restart. In each run, crash the coordinator between the seal and the
roll to the next segment. Run [the example](https://github.com/bringhurst/quorumkit/blob/master/lean/examples/segmented-log/Seal.lean):

```sh
lake build QuorumKit.SegmentedLog.History
lake env lean --run lean/examples/segmented-log/Seal.lean
```

```text
saved 7 7 6, promised 6
sealed 6, next offset 30, late append false
saved 7 7 6, promised 6
sealed 7, next offset 31, late append false
saved 7 7 7, promised 7
sealed 7, next offset 31, late append false
```

The first six records occupy offsets 24 through 29. Only the last
run lets the writer issue Bob's receipt before the seal. In the
middle run C saves the fee as it closes. Bob gets no early receipt
in either of the first two runs. Only one of them keeps his fee.

## Why wait for every disk?

[The writer](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/Active.lean)
keeps each disk's highest durable count. The smallest count tells the
writer how many receipts it can issue. Sending A's ACK twice cannot
raise C's count. `committed_iff` in the [active log proof](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/History/Active.lean)
checks all the copies, including the writer's.

A replica can queue several records before a sync. Suppose the queue
holds 6, 7 and 8. Flush the first two, send the cumulative ACK and crash.
The replica must recover through 7. It can ask for 8 again. Run
`lake build HistoryTests.Active HistoryTests.Seal` to check the queue
and the delayed ACK. `Run.committed` in the [seal proof](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/History/Seal.lean)
shows why each replica still has the committed prefix after restart.

The metadata group commits its intent to close. Each responding disk
locks out appends, drains its queue and saves a fence that survives a
restart. Only then can it [report the length](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/Seal.lean).
The model compares the records themselves. It needs one or more intact,
compatible reports from distinct copies of this segment and generation.

Pick the shortest report. Its disk has every record it ever acknowledged.
[Run.fence and survives](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/History/Seal.lean)
cover ACKs delivered on either side of the seal. The argument assumes
one writer sequence, honest reports, authenticated senders and durable
saves. A failed save stops the disk until it recovers a complete image.
No receipt can recover data after the loss of every intact copy.

## How much of the file survived?

Start at offset 70 in log 7. Record 41 has an empty payload. Record 42
has three bytes. [Each frame][frames] starts with four eight-byte numbers:
the request ID, log ID, log offset and payload length. The first frame
starts at byte 0 and the second at byte 32. The host syncs both frames
and publishes a marker for two records through byte 67, exclusive.

Crash part way through record 43. Run `lake build HistoryTests.Batch`
from the checkout root to [cut the third frame at each byte][cuts].
Reopen with a stale index that points to byte 100. The scan still finds
`[0, 32]`. A cut inside the first 67 bytes stops recovery.

Keep the marker and change the second record's offset to 72.
[positions][frame-proof] checks every offset, including 71 for that
second record. It also checks the log, replica and request numbers.
The storage model assumes the host preserves synced bytes and publishes
the marker by atomic replacement followed by a directory sync. The
position check alone cannot detect a changed payload or an old disk.

[frames]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/Batch.lean
[cuts]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Batch.lean
[frame-proof]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/History/Batch.lean

<span id="can-bo-read-past-the-seal" />

## Can Bob read past the seal?

Go back to the first run. Bob visits the north office with a question
about offset 30. The disk there still has seven records. Which segment
should the clerk open?

Look at `saved.readSeal first.saved` in the example. The clerk gets
six records, through offset 29. Even a disk with a seventh record must
stop there. Offset 30 belongs to the next segment. In the other two
runs it holds Bob's fee in the old one.

The [directory](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/Directory.lean)
orders the seal and roll. On restart read its committed entry. A repeat
cannot change the length or pick another successor. In the
[read proof](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/History/Directory.lean),
`verified` checks the closed prefix and `contiguous` locates the next
start. `acknowledged_read` follows every acknowledged record to a
verified replacement.

While the segment is open, `localTail` can show an old or pending
charge. `freshTail` needs a host read barrier covering the current entry
and writer count, plus a disk that has caught up.

## Who finishes an interrupted roll?

Before asking any disk to close, the coordinator saves the operation
number, the current assignment and the next writer and copies in one
metadata slot. A restart reads [that slot][roll]. If the slot still
shows the intent, ask a fenced disk for its report again. A published
seal needs only the link to the next segment. Once the link commits,
return that same successor on every retry.

Try [two coordinators][race] on a segment starting at offset 24:

```sh
lake build HistoryTests.Roll
```

In `compete`, disk 3 reports one record and disk 2 reports two. Each
coordinator hears from just one disk. Which offset starts the next
segment? The first seal to commit fixes the answer. Disk 3's report
puts it at 25. Disk 2's puts it at 26. Losing the reply to the seal
or the link leaves the answer unchanged.

[scheduled_roll][progress] assumes the metadata group orders the changes,
processes a valid publication and runs a link request if one is still
needed. It proves that the chosen prefix and successor then stay fixed.
Progress needs an intact report and a working metadata quorum. The proof
sets no deadline.

[roll]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/Roll.lean
[race]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Roll.lean
[progress]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/History/Roll.lean

## Which two records does Bob read?

The Registry records fees 41 and 42 in log 7. The first segment starts
at offset 0. Bob loses the reply for 42 at offset 1. The coordinator asks
C to seal the segment and crashes after C saves its fence. The next
coordinator reads the committed intent and asks C again. C reports a
final length of two. The new writer starts at offset 2 and appends 43.

Run [the lost reply test](https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/LostReply.lean)
from the checkout root:

```sh
lake build HistoryTests.LostReply
```

Bob retries request 42. His saved result names offset 1 in segment 0.
A read of two records from log offset 1 includes the record at that
offset and returns `[42, 43]`. A successor starting at 3 would leave a
gap. The reader asks for a retry. When the metadata group advances the
log start to 2, the original offset expires.

[Each page](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/Read.lean)
covers one segment. A sealed page uses the published prefix. A follower
can stop at the last committed count it heard. A fresh read needs a
barrier and a copy that has caught up. Check the identity of each
successor, including empty segments that share a starting offset.

[The position proof](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/History/Read.lean)
uses those links to place every record at its original offset. The host
must get the first segment from current metadata, authenticate the commit
count and read intact copies. The retry also needs a durable result table.

### What does a retry need after expiration?

Run `lake build HistoryTests.AppendJournal`. In [readAcrossRoll][append-run],
the writer gets both acknowledgments for 43. The partition group commits
the exact record they cover. A restart applies that same frame without
collecting the acknowledgments again. Bob reads `[42, 43]` across two
segments. After expiration a new read at offset 1 gives him the new log
start, 2. Retrying request 42 still returns `(7, 1)`.

[The journal][journal] keeps a copy of every request and its bytes for
the life of this log. This policy lets the service reject a retry with
different bytes. The table grows with the log. The host must restore the
latest committed table before handling a retry. [Continues.preserves][results]
follows the saved position through each append, roll and expiration.

Before dropping a segment, read its committed link again. In `staleLink`,
the next segment has the right number and offset. Change its generation,
writer or copy list. [expire_assignment][results] checks the link against
the installed assignment when the log start reaches the active segment.

[append-run]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/AppendJournal.lean
[journal]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/Journal.lean
[results]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/History/Journal.lean

## Which snapshot survives a power cut?

The partition group appends 41 and 42, then stops the writer.
The [snapshot][snapshot-image] covers three commands and two records.
Alice's correction still has log offset 1. The next command to replay
is the roll in slot 4.

Write the saved results under a fresh name, newest first. Sync the
file and its directory. Write and sync a manifest with the applied slot,
first and active segments, stop flag, record count and byte count.
Replace the old manifest. Can the archive remove slot 2 yet?

Cut power before the next directory sync. The old manifest can come
back. If it covers only slot 1, the archive needs slot 2 to recover
Alice's correction and slot 3 to stop the old writer. After that sync,
[Run.published][published] shows why the archive can remove slots 1
through 3 in any number of steps.

Run both checks from the checkout root with Lean and
[uv](../how-to/build-and-test.md#check-the-python-code):

```sh
lake build HistoryTests.SegmentSnapshot
uv run --locked pytest -q tests/simulation/storage/test_publication.py
```

[The model][power-cuts] tries a crash at every payload byte and every
sync. [A second reader][byte-reader] checks the frame bytes and the
first remaining slot across two replacements. All five cases pass.
Even after expiration, a second request 42 or a gap at offset 0 makes
the table unusable. The host must protect synced files against damage
and rollback. A missing file stops recovery.

[snapshot-image]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/Snapshot.lean
[published]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/History/Publication.lean
[power-cuts]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/SegmentSnapshot.lean
[byte-reader]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/storage/test_publication.py

## When can Alice stop waiting?

Alice asks the south office to append request 42. The north office
acknowledges the write twice. The archive stays silent. Can Alice get
a position for the record?

Run these checks from the checkout root:

```sh
lake build HistoryTests.AppendProgress HistoryTests.RepairProgress
```

In [the first run][wait-run], the committed count stays at zero. Give
the writer a covering acknowledgment from each disk. With the same
leader and assignment, [Receives.all_saved][wait-proof] takes the last
of those arrival times. Every later count covers the record. A majority
of the partition group must be able to communicate, apply the next
journal update and save the result before the service can reply.

Keep the service running and fire Alice's timer. A deadline before
admission gives her a refusal. A deadline after admission leaves the
outcome unknown if the reply has yet to arrive. [first_answer][wait-proof]
checks both orders. A late reply leaves Alice's first answer alone.
If neither the timer nor the reply arrives, she can wait forever.

In [the repair run][repair-run], the archive grants the sender credit
for one record and two bytes. The next record needs three bytes. Grant
the extra byte and watch it reach disk. [Service.catches_up][repair-proof]
starts after the last restart. It needs a live source for the fixed seal,
credit, scheduled sends, delivery after retries, a working disk, a return
path for acknowledgments and a metadata quorum to publish progress.
The run stops each service in turn. After the last publication the
sender can wake up without sending another packet.

[wait-run]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/AppendProgress.lean
[wait-proof]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/History/AppendProgress.lean
[repair-run]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/RepairProgress.lean
[repair-proof]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/History/RepairProgress.lean

## Can the archive delete the old file now?

Bob still has the first segment open. The archive also has it open to
repair another disk. Advance the log start to 2. New readers must move
on. Can the archive delete the file when Bob closes it?

Run `lake build HistoryTests.Retention` from the checkout root.
In [the race][file-race], Bob's close leaves the repair running. Each
open has a **pin**, a ticket that keeps the file on disk. The file can
go after both tickets come back. The host checks the committed log start,
segment identity, copy number and directory revision under the same lock
it uses to open and delete the file.

Repeat the run. This time stop the process with both handles open before
the log start moves. After those handles close, the new process opens the
same disk. It gives the first reader serial number zero again. Deliver
Bob's old close. [Session.stale_close][pins]
shows why the new reader keeps the file. The host must give each process
a fresh increasing number. [Holding.protected][pins] covers the time
between opening a file and releasing that particular ticket.

[file-race]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Retention.lean
[pins]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/History/Retention.lean

### Can the archive still read three copies?

The archive copies records 41 and 42 from disk 3 to disk 4. The
metadata group adds 4, then retires 3. Bob closes his reader and
the repair finishes. Lose contact with 4. Can the archive unlink 3?

Run `lake build HistoryTests.Reclamation` from the checkout root.
In [move][erase-run], the archive still needs three readable copies.
It checks 1, 2 and 4 again at deletion. Losing disk 4's report stops
the unlink. [erased_live][erase-proof] counts the files after a successful
unlink. The host must check that the remaining disks are on separate
machines and keep them intact through deletion.

In `expire`, the partition advances its first readable offset to 2.
Crash after saving that command and before applying it. Recovery applies
the saved command. After the last close, the archive can remove the
expired file. Bob can read 43 at offset 2. Alice can still recover
`(7, 1)` from the request table.

Repeat the repair with the same offsets in a new generation. The
[copy owner][files] checks both ends of the partition before using a
file. A directory from the old generation cannot complete the repair.
The host must check the committed directory for each segment between
those ends. A new writer cannot start from a directory entry alone.

[erase-run]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Reclamation.lean
[erase-proof]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/History/Reclamation.lean
[files]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/Reclamation.lean

## Did the writer wait for the last ACK? {#could-a-late-save-hide-an-early-receipt}

Run `lake build HistoryTests.AppendResults`. Give each reader the same
seven charges at the end of the run. In the [first run](https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/AppendResults.lean),
C's seventh ACK reaches the writer before issue. In the second it arrives
later. All three lists pass the prefix check. `checkIssue` names copy 3
and its count of 6 in the second run. Mark a gap in the ACK tape and it
returns `missing`. The final lists still pass.

[The checker proof](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/HistoryChecks/Proofs/AppendResults.lean)
uses the same [append rules](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Specification/AppendResults.lean)
as the [writer proof](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/History/AppendResults.lean).
Cut the tape at issue even if the reply arrives after the seal. Compare
bytes only on a read that covers the original offset. A short read gives
`none`. A seal of seven confirms the length alone.

## Replay two failures

Build the C++ scheduler and the Lean rules from the checkout root.
The scheduler prints one delivery sequence per line. Run the model
on each line to see the disk images after those deliveries.

```sh
work=$(mktemp -d)
cmake -S tests -B .lake/build/smoke-cmake
cmake --build .lake/build/smoke-cmake --target segment_schedule
lake build QuorumKit.SegmentedLog.Directory
.lake/build/smoke-cmake/segment_schedule all > "$work/deliveries"
lake env lean --run tests/simulation/storage/Segment.lean < "$work/deliveries" > "$work/images"
head "$work/images"
```

The [reader](https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/storage/segment.py)
rebuilds each disk from the deliveries. In the same shell, use
[uv](../how-to/build-and-test.md#check-the-python-code) to run all three
searches and compare the replay with the saved images.

```sh
uv run --locked python tests/simulation/storage/segment.py --record "$work/seal.replay"
uv run --locked python tests/simulation/storage/segment.py --replay "$work/seal.replay"
uv run --locked python tests/simulation/storage/segment.py --replay tests/simulation/storage/seal.case
```

The [scheduler](https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/storage/segment.cpp)
starts with record 41 on three disks and 42 in flight. A and B save
on delivery. C stages and flushes separately. Try one crash at C and
one duplicate of its first ACK. Check every prefix, including schedules
that never finish. A terminal has no delivery left. Depth counts the
longest shortest path to a state.

| Rule | States | Transitions | Depth | Terminals | Cutoffs |
| --- | ---: | ---: | ---: | ---: | ---: |
| All disks | 972 | 3546 | 13 | 3 | 0 |
| Count A and B alone | 972 | 3546 | 13 | 3 | 0 |
| Report before fencing | 1026 | 3789 | 13 | 3 | 0 |

Read [the short runs](https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/storage/seal.case).
Uppercase letters deliver the append. Lowercase letters deliver ACKs.
In `two`, the writer commits 42 after A and B reply. C seals just 41.
In `early`, C reports 41, then saves 42. All three ACKs arrive. In both
runs the writer commits a record that readers cannot find in the sealed
segment. The full run checks 10,884 observations and finds 112 failures
across the two weaker rules.

Progress during a failure needs a live metadata quorum, a stable
leader, delivery from at least one intact disk and space for a new
set of copies. No timeout can produce a seal.

[Find room for three copies](stores.md). The north office has two
empty disks. Can it use both?
