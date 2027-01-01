---
sidebar_label: The missing decision
description: Stop the coordinator after it tells west. Recover the decision in three ways.
---

# Can east release its reservation?

The west and east offices have agreed to move the district boundary
if both groups can reserve the space. East (8) saves a yes for
transaction 41. The coordinator tells west (7) the answer and loses
power before it can tell east.

Wait a minute. Can east give the space to another district?
Wait until Monday. What has changed on disk?

Try both votes at west. A yes lets the coordinator commit. A no makes
it abort. East sees the same disk and silence in both runs. Guessing
either answer gets one run wrong. [Try any local rule](https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/TwoPhase.lean)
that takes east's disk as input.

## Which record can east reopen?

Each group [checks its own checkpoint][image] against transaction 41,
the ordered list `[7, 8]` and its own group number. East finds a yes
and no result. That pair still reserves the space. West finds its vote
and a saved result. A retry at west can read it immediately.

The [proof][reopen] uses the rule that commit needs every group's yes.
A saved commit without the local yes fails the check. An abort can
arrive before a prepare. The store must return the latest complete
record and protect it from damage. Keep the record for retries. This
model gives no rule for deleting it.

[image]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/AtomicCommit/Checkpoint.lean
[reopen]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/AtomicCommit/History/Checkpoint.lean

## Where can the answer survive?

- `two` uses [two-phase commit](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/AtomicCommit/TwoPhase.lean).
  Each participant saves its vote. The coordinator saves one decision
  before sending it. Here east can reach only the coordinator. It waits
  for that disk to come back.
- `one` runs Paxos for the coordinator's decision. A and B accept it.
  The new leader asks both participants for their votes again, then
  recovers the slot from B and C. This run needs both participants for
  the second query. A stays down.
- `each` runs [Paxos Commit](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/AtomicCommit/Replicated.lean).
  Each group proposes its own vote directly. The new leader asks B
  and C for each slot. It proposes rejection for an empty slot. Here
  B remembers both votes. The leader can recover them without asking
  the participants again.

See Gray and Lamport, [Consensus on Transaction Commit](https://arxiv.org/abs/cs/0408036),
§§3.1 and 4.2. Each participant is a replicated group. Count a committed
entry there as one save. Count individual saves at A, B and C. Each
fresh slot has one first proposer at ballot 1. Recovery uses ballot 2.
Count each send to one destination, including replies. We send to two
acceptors per ballot and finish both slots even after a rejection.
These counts describe this schedule.

Give each send 1 ms and each save 2 ms. Run them in order. A crash
adds 50 ms before recovery. Reading a checkpoint takes no time here.
Measure the wait from east's saved yes through its saved result.
For `two` east waits for four more sends and three saves. Predict
its wait with the coordinator down. A longer outage adds the same
amount to the wait.

## Replay the cut

Run [the three protocols](https://github.com/bringhurst/quorumkit/blob/master/lean/examples/atomic-commit/Decision.lean)
with `--trace` to see each message, save and crash. The
[observer](https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/storage/test_decision.py)
checks each notice against the saved votes and quorum replies. It
removes each save in turn and tries releasing east's space early.
Each change fails the check. Install
[uv](https://docs.astral.sh/uv/getting-started/installation/) to run pytest.

```sh
lake build QuorumKit.AtomicCommit.History QuorumKit.Paxos
uv run --locked pytest tests/simulation/storage/test_decision.py
lake env lean --run lean/examples/atomic-commit/Decision.lean
```

```text
two yes live: commit, 5 saves, 6 messages, east waited 10 ms
one yes live: commit, 6 saves, 10 messages, east waited 16 ms
each yes live: commit, 8 saves, 12 messages, east waited 22 ms
two no live: abort, 5 saves, 6 messages, east waited 10 ms
one no live: abort, 6 saves, 10 messages, east waited 16 ms
each no live: abort, 8 saves, 12 messages, east waited 22 ms
two yes crash: commit, 5 saves, 6 messages, east waited 60 ms
one yes crash: commit, 10 saves, 22 messages, east waited 86 ms
each yes crash: commit, 16 saves, 28 messages, east waited 104 ms
two no crash: abort, 5 saves, 6 messages, east waited 60 ms
one no crash: abort, 10 saves, 22 messages, east waited 86 ms
each no crash: abort, 16 saves, 28 messages, east waited 104 ms
```

## Why can a single no stop a commit?

Freeze the ID and list of groups before preparing. A yes requires a
durable reservation. A commit needs every yes. Find the group whose
slot chose no. A leader announcing commit would need a second value
in that slot. [Consensus rules this out](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/AtomicCommit/History/Replicated.lean).
[The Paxos proof](https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/PaxosCommit.lean)
connects that argument to the host check on fresh proposals.

[The decision contract](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Specification/AtomicCommit.lean)
covers agreement and preparation. [Recovery](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/AtomicCommit/History/TwoPhase.lean)
keeps terminal answers. Isolation and the point when readers see the
new map need separate rules. Progress needs live participant groups,
delivery, working disks and, for each Paxos instance, a stable leader
and a majority. A missing reply can keep a group waiting indefinitely.

[Follow a receipt across a move](receipts.md). Can Bob tell when
the old writer stopped from his two replies alone?
