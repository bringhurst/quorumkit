---
sidebar_label: The shop after a crash
description: Run one sale through three metadata services and replay the two views offline.
---

# Where is Bo's receipt?

Ada buys *Steve* at key 14. Bo buys *Shirley* at key 1 and loses the
reply. Both sales went to group 7. The shop cuts its range at zero,
moves the data and joins the two children. Bo's receipt still names
**log 7, offset 1**. Look there for the original sale.

## Start with the customer's copy

[Read the eleven observations](https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/storage/shop/native/customer.case).
The first number on each line gives the event's position in the run.
A sale gives the order, key, name, log and zero-based offset. The retry
uses order 42 again. Compare the two complete reads of log 7.

Run this from the repository root with Lean and Python 3.11 or newer.
The [reader](https://github.com/bringhurst/quorumkit/blob/master/lean/examples/history_checks/Shop.lean)
imports just the executable checkers. No voter needs to be running.

```sh
lake build QuorumKit.HistoryChecks.Proofs
python3 -B tests/simulation/storage/replay.py \
  tests/simulation/storage/shop/native/customer.case \
  tests/simulation/storage/shop/native/operator.case
```

```text
shop2 native customer
  lists: pass
  receipts: pass
  issue: missing issues
  ownership: missing grants
  lineage: missing paths
  journal: missing tick 32 issue 41
  spares: missing reservations
  copies: missing retirement
shop2 native operator
  lists: pass
  receipts: pass
  issue: pass
  ownership: pass
  lineage: pass
  journal: pass
  spares: pass
  copies: pass
```

`missing` means the evidence leaves that question open. For example,
Ada has a reply at tick 32. Only the [operator recording](https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/storage/shop/native/operator.case)
shows the three saves, ACKs and issue that came before it. The shop
[observer](https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/storage/replay.py)
checks journal entries, reservations and copy changes in Python. It
[walks the ring](https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/storage/assignments.py)
one key at a time. Each intent names the source rows, target rows and
participants. Check both neighbors and every retirement and activation.

The entry that grants a range also names its active segment. At tick
134 group 13 saves `segment 3 0 0 1 1,2,4`. Read that as generation 3,
segment zero, starting offset zero, writer 1 and disks 1, 2 and 4. The
shop restores that assignment from the snapshot. Replace disk 4 with 3
in the journal and replay reports the mismatch at tick 146.
The Lean checks cover lists, receipts, issue, grants and inherited paths.
The host must justify the starting state, identities, decoding and order.

## Run the shop

```sh
./test.sh
(cd api/java && ./gradlew build -Pswim=true)
python3 -B tests/simulation/storage/shop.py model native java
```

The [same shop](https://github.com/bringhurst/quorumkit/blob/master/lean/examples/storage/Shop.lean)
runs once per host. Find the recordings in `.lake/build/shop/` under
`model`, `native` and `java`. The runner compares each new recording
with the saved schedule. The leader and Raft term can vary. Replay
checks that the new leader comes from a later term.

| Metadata service | Saved customer and operator recordings | What runs |
| --- | --- | --- |
| Model | [Both views](https://github.com/bringhurst/quorumkit/tree/master/tests/simulation/storage/shop/model) | An ordered journal per group. The next coordinator reads the committed seal. |
| [Native driver](https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/storage/metadata.cpp) | [Both views](https://github.com/bringhurst/quorumkit/tree/master/tests/simulation/storage/shop/native) | Three C++ Raft drivers per group with memory disks, a virtual network and fresh read barriers. |
| [Java host](https://github.com/bringhurst/quorumkit/blob/master/api/java/examples/org/quorumkit/registry/Metadata.java) | [Both views](https://github.com/bringhurst/quorumkit/tree/master/tests/simulation/storage/shop/java) | Java `Simulation` groups on one clock. The host reads with a quorum and reopens the snapshot through the Java API. |

All three runs have 162 events and the results above. The native and
Java services commit the metadata. The data disks, writer epochs,
allocator and observer remain in the Lean example. Neither host runs
physical data I/O, disk replacement or a live SWIM exchange. The
[exchange experiment](exchange.md) covers the last of those separately.
No result here establishes the correctness of a host implementation.

## Move the crash

1. Start with groups 7, 8, 9 and 10 on `[12,4)`, `[4,6)`, `[6,8)` and
   `[8,12)`. The writers use separate data disks 1, 2 and 3 on A, B and C.
   D has disk 4 in a fourth zone. Groups 7 and 13 use metadata voters
   `a`, `b` and `m`. The other groups use `a`, `b` and `c`.
2. Issue both receipts. Lose Bo's reply. Only C has a third, pending sale.
   Pause reader 2. Isolate host C. Freeze group 7 and seal from A and B
   at length two. Crash the coordinator before opening either child.
   At tick 63 the next leader recovers the same six journal entries.
   At tick 64 it reads group 10's intent. Replay that intent on the
   initial map and check the freeze in group 7's journal.
3. Give `[12,0)` to group 11 and `[0,4)` to group 12. Verify the order
   results at each child. Prepare the reserved groups and commit operation
   51. Reject an old coordinator command, route and mixed inventory.
4. Give disk 4 to plan 61. Plan 62 must wait. C returns with the extra
   suffix. Group 12 finds Bo's order in its transferred results. Trim C
   against the seal, copy the two records to D, publish D and retire C.
   Check three good copies again before deletion at tick 101.
5. Seal the empty child tails. Merge the siblings into group 13 with
   operation 52. Reopen from its snapshot, heal the links and resume
   reader 2. Append *Luna* at offset zero of log 13. Read the journal
   at a quorum and match the snapshot and new sale before reading the
   active tail. Compare the original seal on A and D.

The virtual clock advances once per recorded event. Replies take 10,
2 and 10 ticks from their matching calls, counting Bo's retry separately.
The first new write enters 99 ticks after the first retirement. The
schedule includes two handoffs and a repair in that interval. Count 18
data saves: nine sale flushes, the pending suffix, six fences, a trim
and the spare flush. The stream moves 31 payload bytes. These are
synthetic measurements. Keep the tape out of application telemetry.

## Change one fact

Use [uv](https://docs.astral.sh/uv/getting-started/installation/) to run
`uv run --locked pytest tests/simulation/storage/test_shop.py`. The
[tests](https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/storage/test_shop.py)
duplicate Bo's reply and delay Ada's until after retirement. Both pass.
Give Bo offset zero on retry. Ticks 42 and 93 now disagree. Move Ada's
admission past retirement and the old grant fails. Drop the fence at 58
and the handoff becomes inconclusive. Moving the issue ahead of C's
save leaves both final lists equal. Swap the two group IDs in the
split intent. The first activation now sends key zero to the wrong child.

Record a known hole as `gap fence`, `gap grant` or `gap ack`. Preserve
source sequence numbers. Use a new recording after a change of starting
state. Never sort clocks from different hosts to manufacture this order.
See [the evidence table](evidence.md) for the scope of each result.
