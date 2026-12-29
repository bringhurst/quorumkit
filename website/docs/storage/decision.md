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

## Replay the cut

Run [the three protocols](https://github.com/bringhurst/quorumkit/blob/master/lean/examples/atomic-commit/Decision.lean)
with `--trace` to see each message, save and crash. The
[observer](https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/storage/test_decision.py)
checks each notice against the saved votes and quorum replies. Remove
any acceptor's save and the next reply fails the check. Install
[uv](https://docs.astral.sh/uv/getting-started/installation/) to run pytest.

```sh
lake build QuorumKit.AtomicCommit.History QuorumKit.Paxos
uv run --locked pytest tests/simulation/storage/test_decision.py
lake env lean --run lean/examples/atomic-commit/Decision.lean
```

```text
two yes live: commit, 5 saves, 6 messages
one yes live: commit, 6 saves, 10 messages
each yes live: commit, 8 saves, 12 messages
two no live: abort, 5 saves, 6 messages
one no live: abort, 6 saves, 10 messages
each no live: abort, 8 saves, 12 messages
two yes crash: commit, 5 saves, 6 messages
one yes crash: commit, 10 saves, 22 messages
each yes crash: commit, 16 saves, 28 messages
two no crash: abort, 5 saves, 6 messages
one no crash: abort, 10 saves, 22 messages
each no crash: abort, 16 saves, 28 messages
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
