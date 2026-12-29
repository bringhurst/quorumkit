---
sidebar_label: Checks by claim
description: Find the proof, failure and host obligations for each storage rule.
---

# What does each check establish?

Bob shows you [two replies](receipts.md) that both say `(4, 1)`.
Can you tell whether three disks saved his fee? Look for the ACKs
from each disk at the writer. [Compare the two recordings](recordings.md)
to see which answers need the operator's copy.

Read each theorem under its hypotheses. A protocol proof starts with
legal steps. A checker proof starts with decoded observations. Each
recording covers just its own inputs. A passing replay cannot prove
progress or recover a missing event.

## Checks for a caller

| Claim and assumptions | Lean result | Test scope and weaker rule | What the host must check |
| --- | --- | --- | --- |
| One initial value, ordered calls and a proposed register order | [input, check_iff, linearizable][register] and [ABD's construction][abd] | [12 C++ fixtures](../abd/history.md). Try all eight orders of the two reads with or without Alice. Dropping her write loses Steve. | C++ emits invocation positions. Lean checks each order. Record all sessions and justify refusals. The search has no general completeness proof. |
| Committed lists start at the same origin | [difference_iff, check_iff][lists] | [Three readers][readers]. A different value at offset 1 fails. A shorter matching list passes. | [Installed checker and five SDKs](readings.md). Restore each reader's own prefix. Use a separate barrier for freshness. |
| Correct learners announce one proposed value | [check_iff][decision] | [One drawing][readers]. Repeat a learner, change the winner or invent a proposal. Replay Paxos and BPCon announcements. | Lean fixtures. The host identifies correct learners and the proposal set for this instance. |
| Every active disk saved the charge before commit | [all_copies_saved][issued] and [issue_iff][receipts] | [Three disks, seven records](seal.md). Move C's last ACK past commit, then mark a gap. | Record the active generation and authenticated ACKs at the writer. |
| The original charge survives sealing and retry | [read_committed_record][issued], [seal_iff, read_iff, conflict_iff][receipts] | Cut the seal, change one byte or move request 42 to another offset. Two copies of the reply pass. | Both caller reads and the operator seal. Keep stable request IDs and save the result with the charge. |
| A handoff preserves the path for each key | [inherit_split, inherit_merge, survives][lineage] and [path_iff, position_iff][receipts] | [Two children and a merge](transfer.md). Joining both lists end to end changes Bob's path. | All eight affected keys in operations 51 and 52. Verify each link against the committed image. |
| Every admission has the only live grant | [ownership][routes], [transfer][transfer] and [check_iff][ownership] | [Quiet handoff](routes.md). Open two gates before the next call or move one admission past retirement. | Replay every change in both moves. The host must save each stop and record the moves even during idle periods. |

## Rules for a service

| Claim and assumptions | Lean result | Experiment and failure | What the host must check |
| --- | --- | --- | --- |
| A full map gives one owner per key | [split_keys, halves, rejoin][arc] and [unique, covers, outside_split][map] | [256 arcs, 65,536 pairs](ring.md), a two-key ring and seven 64-bit boundaries. Including both ends gives zero to two owners. | Group 7 splits `[12,4)` at zero. Use the same key function on every host. |
| A join moves only the keys won by the new rendezvous candidate | [stable][rank] | [80 keys, four groups then five](ring.md). Modulo moves 64 keys, rendezvous moves 20. | Lean experiment. Keep the score and tie rule stable. No universal balance claim. |
| Old routes grant no authority | [admitted, replay, stopped, absence][routes] | [Term 90 to term 1](routes.md). Omitting the generation accepts a delayed command on the same group. | The new owner rejects the old command and batch. Authenticate the sender and preserve boot IDs. |
| A follower waits for the disk job before replying | [Raft crash cuts](../raft/crash-cuts.md) | [Cut power before a flush](../raft/acknowledge.md). A reply on queueing loses Steve after an election. | Installed Raft driver and offline checker. Send a successful acknowledgment only after the disk has saved the entries. |
| An eligible leader keeps the committed bytes | [Run.read, Run.agreement](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/History/Replication.lean) | [Four elections](election.md). The archive has the right length and the wrong name at offset 1. [Repair the disk](election.md#can-the-archive-rejoin-after-a-crash) and try again. | Lean model and C++ example. Order metadata decisions, fence old epochs and check syncs before counting acknowledgments. |
| All active copies cover each acknowledged position | [committed_iff][active], [Run.fence, survives][seal] | [Two records and one restart](seal.md). Counting two disks or reporting before fencing loses a charge. | The sealed log reopens on another voter. The host must drain writes and fence before reporting. |
| A committed seal and successor stay fixed | [unique, opened, contiguous, fresh][directory] | [Three cuts around a flush](seal.md). A local tail can show a pending charge. | The new leader recovers length two. Order directory edits through a live group and require a complete prefix. |
| Reads keep the original log offsets across a roll | [fresh_page, follower_page, sealed_page, collected, read_position][pages] | [Lost reply](seal.md#which-two-records-does-bob-read). Skip an empty segment, repeat a page or change one log ID. | Lean model. Read the current log start and successor links from committed metadata. Check the source of each commit count. |
| Replacement preserves the seal and the required copies | [after_repair, erase_safe][inventory] | [Returning disk](exchange.md). Targeting a reused address deletes the new copy. | Disk 4 replaces 3. Verify the revision, identity, retirement and remaining copies under the deletion lock. |
| Each transaction has one outcome and every commit has all prepares | [Step.stable, Safe.contract][two], [replicated, blocks, paxosCommit][commit] | [Two participants and 12 schedules](decision.md). A local timeout fails one of two indistinguishable runs. A missing prepare defeats a commit. | Both moves use two-phase votes in replicated groups. Paxos Commit uses Lean replay. Authenticate each vote and fix the roster. Isolation needs its own contract. |
| A map change waits for its participants | [reserved, forward_only, verified, published, activated][transfer] | [Neighbor race](transfer.md). Serving on intent opens a second writer. Two disjoint edits finish in either order. | Both map commits use five prepares. Save reservations and operation IDs, then finish forward after freezing. |
| Selected stores meet policy | [selected_from, different_hosts][selection] | [2,111 inventories, three policies, two rankings](stores.md). Counting disks puts two copies on A. | The replay uses fixed stores. The host must provide current capacity and failure domains. |
| A move owns its spare and respects both joint majorities | [one_plan, joint, change, recovered, retire][repair] | [Two plans, four membership entries](stores.md). A zone loss defeats the temporary group of four. Voter names alone miss a stale index. | Plans 61 and 62 race for D. [Java restart tests][fleet] cover voter changes. Serialize capacity updates and confirm the live configuration. |
| Delayed reports cannot undo a leave | [merge_self, merge_comm, merge_assoc, leave_wins][exchange] | [Three peers, nine ticks](exchange.md). Sending only unspent rows leaves C behind. | Lean exchange. Persist incarnations and leaves. Fair delivery and a live holder of each winning row allow convergence after changes stop. |
| Stream credits survive a smaller offer | [Safe.replay, keep_credit, in_order, admitted][stream] | [Two in-flight records](stream.md). Cutting the byte edge strands the second frame. Compare two windows on 24 records. | D flushes the repair before sending its ACK. Authenticate the generation and reopen the same sealed feed. Check source admission at each request. |
| A reconnect can recover a known request | [original_position, prior_result, unique_records, position_taken][requests] | [One lost reply](stream.md). A stream sequence alone leaves the outcome unknown. | All three services return `(7,1)` for Bob. Transfer the results and restore them before serving after a crash. |

## What if the application callback never ran?

Alice sends correction 42 for file 1042. Each of three disks saves
records 41 and 42, acknowledges both and restarts. The partition group
commits the correction in slot 2. Cut power to the archive after it
saves that slot and before it applies the command. Can Bob still read
Alice's bytes at offset 1?

Run `lake build HistoryTests.PartitionHost` from the checkout root.
In [from_copy][callback-run], choose any of the three data disks. Give
it an unfinished tail and an old byte index. [Execution.from_disk][from-disk]
connects the frame it reopens to [Alice's saved result][contract].
A retry with `[42, 0, 255]` returns `(7, 1)`. Bob reads those same bytes.
A different payload cannot recover that position under request 42.

Follow the archive through [two restarts][callback-run]. The first one
applies the command from disk. The second one leaves the result alone.
Move the crash before the save and the group has to send the command
again. [Execution.project][callbacks] proves which partition decisions
the host model applies, including during [snapshot recovery](seal.md#which-snapshot-survives-a-power-cut).

The host authenticates acknowledgments and committed commands. It saves
each partition slot and its commit marker together. It drains callbacks
before restarting. A fresh read needs all the live pages at one barrier.
The proof covers this model under those assumptions.

[callback-run]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/PartitionHost.lean
[contract]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Specification/Append.lean
[callbacks]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/History/Host.lean
[from-disk]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/History/Append.lean

### Can a late callback finish a new save?

[Restart the archive](lost-reply.md#can-an-old-callback-finish-a-new-save)
with two saves numbered 1. Check which callback changes the disk.

Start the same correction on a [worker][worker]. The first save has
ticket `(1, 1)`. Restart the worker, send the command again and deliver
the old callback. The second save has ticket `(2, 1)`. It still needs
its own disk completion.

Run `lake build HistoryTests.PartitionHost` again and follow `retrySave`
in [the example][callback-run]. [Dispatch.duplicate][tickets] checks
that no later job can use the old ticket. [Dispatch.project][dispatch]
maps accepted packets, completions and restarts to partition events.
An ignored callback leaves the disk, job and application alone.

After the new save, start a snapshot. Lose the reply to the directory
sync just after rename. `failedSync` stops there. Which position will
Alice get if the old manifest comes back? [Dispatch.recovered_append][synced]
constructs a restart with either manifest. Both return `(7, 1)`.

The host must route callbacks to the right partition and give each
open a fresh incarnation. Stop old writes before reopening the disk.
Only the notifications can arrive late. The host checks the partition
decision on packet delivery. A completion carries just the ticket and
outcome.

[worker]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/Callbacks.lean
[tickets]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/History/Tickets.lean
[dispatch]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/History/Callbacks.lean
[synced]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/History/Synced.lean

## Which line is missing?

Give Bob the [numbered recording][numbered-run] of request 41. The
service saves two bytes, `0` and `255`, in log 7 at offset 0. Alice
loses the reply and retries on a second connection. The coordinator
then crashes between a disk report and the seal. Can Bob check the
seal with the first report alone?

Run `lake build HistoryTests.Recording` from the checkout root.
`correction` has 29 lines. The coordinator needs the report at line 18
because the crash cleared its inbox. [seal_source][seal-source] traces
the new report to a disk that saved its fence. Replace that report with
a seal and the [checker][recording] stops at line 18. Change the last
byte of Bob's read to `254` and the first disagreement is at line 26.

Delete each line in turn. [everyGap][numbered-run] checks that the
reader reports its number, including a missing final `end`. Repeat
with the seven lines of the ownership change. The host must number
facts before they can go missing and write `end` after the last one.
Renumbering the remaining facts can hide a hole.

The [proof of a retry][read-back] uses the same caller contract as the
partition model. It assumes the recording names the actual commands,
saves, acknowledgments and barriers in order. This example covers one
append at a time and closes a fully committed segment.

[numbered-run]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Recording.lean
[seal-source]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/HistoryChecks/Proofs/Seal.lean
[recording]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/HistoryChecks/Recording.lean
[read-back]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/HistoryChecks/Proofs/Observations.lean

## How far did the searches get?

Each breadth-first search keeps the first path to a state. Depth is
the largest such distance. The tests replay every outgoing transition.
A cutoff leaves a search incomplete. The rows below have no cutoffs.
The other experiments use the fixed inputs above.

| Initial state and choices | States | Transitions | Depth | Terminals | Cutoffs |
| --- | ---: | ---: | ---: | ---: | ---: |
| [Three disks at 41, record 42 in flight][search], one restart and one old ACK | 972 | 3546 | 13 | 3 | 0 |
| Same, count only A and B | 972 | 3546 | 13 | 3 | 0 |
| Same, report before fence | 1026 | 3789 | 13 | 3 | 0 |
| [Reused address][returning], one duplicate delete, restart and exchange | 36 | 84 | 6 | 1 | 0 |
| [Four rows][race], two competing edits, one restart, late abort and repeated activation | 202 | 485 | 16 | 2 | 0 |

The [short seal failures][cases] give every delivery. An address-only
delete fails on `delete`. Early activation fails on `split`. Run
`uv run --locked pytest tests/simulation/storage` after `./test.sh`
to repeat the comparisons. Install [uv](https://docs.astral.sh/uv/getting-started/installation/)
first. Keep these synthetic inputs and
records separate from service telemetry.

[register]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/HistoryChecks/Proofs/AtomicRegister.lean
[abd]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ABD/History/Linearizability.lean
[lists]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/HistoryChecks/Proofs/ReplicatedLog.lean
[readers]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Readers.lean
[decision]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/HistoryChecks/Proofs/Consensus.lean
[issued]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/History/AppendResults.lean
[receipts]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/HistoryChecks/Proofs/AppendResults.lean
[lineage]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Sharding/History/Lineage.lean
[routes]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Sharding/History/Routing.lean
[transfer]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Sharding/History/Transfer.lean
[ownership]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/HistoryChecks/Proofs/Ownership.lean
[arc]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Sharding/History/Arc.lean
[map]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Sharding/History/Map.lean
[rank]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Sharding/History/Selection.lean
[active]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/History/Active.lean
[seal]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/History/Seal.lean
[directory]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/History/Directory.lean
[pages]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/History/Read.lean
[inventory]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/History/Inventory.lean
[two]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/AtomicCommit/History/TwoPhase.lean
[commit]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/AtomicCommit/History/Replicated.lean
[selection]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Placement/History/Selection.lean
[repair]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Placement/History/Repair.lean
[fleet]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/test/java/org/quorumkit/registry/FleetRestartTest.java
[exchange]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SWIM/History/Exchange.lean
[stream]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/History/Stream.lean
[requests]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/History/Requests.lean
[search]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/storage/segment.cpp
[returning]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/storage/test_returning.py
[race]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/storage/test_transfer.py
[cases]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/storage/seal.case
