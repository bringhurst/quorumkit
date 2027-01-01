---
sidebar_label: Replication and voters
---

# The second reply came first

The ferry has been out of range for 20 entries. The north office (A)
still has them all. To save a round trip, A sends entries 1–10 and
11–20 without waiting for the first reply. The ferry office (C) saves
both batches in order.

The reply for entry 20 reaches the north office first. A moment later
the ferry confirms entry 10. How far has it caught up?

```text
after reply 2:  max( 0, 20) = 20
after reply 1:  max(20, 10) = 20
```

C checked entry 10 before accepting 11–20. That one check lets A count
the whole prefix through 20 as soon as reply 2 arrives. Reply 1 adds
nothing. Even if C reports a longer log, count only through the end of
the successful request. A hasn't asked about entry 21 yet.

## Fill the pipe

By default A waits for each reply, so you'll need to raise
`max_append_flights` to see this race. Once you let A send several
batches at a time, decide how much work it can leave waiting at C.

| `DriverOptions` | What runs out first? |
| --- | --- |
| `max_append_flights` | Outstanding data requests per follower. Default 1. |
| `max_pending_append_entries` | Entries across those calls. Zero leaves this off. |
| `max_entries_per_append` | Entries in one batch. Default 128. |
| `max_voters_per_append` | Voter IDs across configuration entries in one batch. Default 1,024. |
| `append_bytes_target` | Finish the batch once data reaches this size. One entry can take it over. Zero disables it. |
| `max_bytes_per_append` | Hard cap on data and voter ID bytes per batch. Default 64 MiB. |

Use the same limits on every peer. A follower rejects a batch that exceeds
its entry, byte, or voter limit before it touches the log. A joint
configuration counts each voter ID in both lists, including repeats.

`Submit` checks the data size before writing. `ChangeVoters` checks both
configuration records before catch-up. Leave room for old records on reopen.

Now swap the **requests** instead of the replies. If C hasn't got entry
10 yet, it rejects 11–20. The driver drains outstanding calls and probes
from the last known match. Report timeouts to `Complete` or the drain
can wait forever. Probes, heartbeats, and snapshot installs each run
alone on that stream.

That rejection still tells you C is answering. `last_append_send_ms`
reports the newest send with a current-term reply. `Complete` uses queue
time unless you pass transport send time. Use one clock for reporting.
Raft timers use the driver's event clock.

## Add a voter

The ferry already had a vote while it caught up. What if we want a
fourth machine, D, to earn one? D starts as a **learner**. It receives entries
while A, B and C still make the decisions.

[Read the applied voters](./reads.md#who-can-vote-now). Save the
`MembershipView` with the proposed list. For this change, `expected`
names A, B and C, with no old list and no `target`. Once the operator
approves the move, call `ChangeVoters(now, expected, {"a", "b", "c", "d"})`
on the driver thread.

The driver checks the group, term, configuration index and voter IDs
as it reserves the change. Voter order doesn't matter. If a snapshot
moves the index, read again and get a new approval.

| Result | What to do |
| --- | --- |
| `operation_not_permitted` | Find the leader and start over. Check for a [stale approval](../raft/changing-voters.md#can-bob-still-add-d). |
| `operation_in_progress` | Wait for outstanding entries, a transfer or a voter change to finish. Read again. |
| `invalid_argument` | Fix an empty target list, a duplicate or a bad voter ID. |
| Success | Drive replication. If the lists already match, the driver skips the change. |

The leader keeps D's place through catch-up. Cancellation, timeout or
loss of leadership ends that reservation. Once D catches up, the leader
writes the [joint and final entries](../raft/changing-voters.md) in turn.
`CancelVoterCatchup` works only **before** the joint write. Here's how
the driver decides whether to wait for D:

- `voter_catchup_margin` is how many entries a confirmed learner may trail.
  Zero requires the tip. It must always match through the snapshot base.
- `voter_catchup_timeout_ms = 0` uses the current election timeout.
  `renew_voter_catchup` renews while **every** lagging learner answers
  replication requests within the election window.

### Can A record another fee while D catches up?

The C++ driver pauses proposals during catch-up by default. To let the
current voters keep writing, set `DriverOptions::write_during_catchup`
to `true` before opening the driver. This option applies to data entries.
Read barriers, another voter change and leadership transfer still wait.

Try two voters A and B. Add C and send two fees to all three machines.
Let C save both while B has neither. A still needs B to commit the fees.
If C's answer reaches A at the learner deadline, A cancels the change.
B can still commit the fees with A. See [the two deliveries][fees].

[The proof][learner] follows one reservation in one leader term. A fee
leaves the voter list alone. The commit search counts only the current
voters. Each write leaves room for the joint and final entries. The
leader checks the learner against the latest log and waits for all
pending entries to commit before writing the joint list. New data then
waits until the final list commits.

A growing log can keep a learner behind. Allow time for a quiet interval
or reduce the incoming write rate. A successful write gives no assurance
that the learner will join.

[fees]: https://github.com/bringhurst/quorumkit/blob/master/tests/cpp/raft/driver_guard_smoke.cpp
[learner]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Membership/Learner.lean

### When does the change finish?

Keep ticking once D catches up. The first tick after the joint write
opens a new election window for quorum contact. Commit still needs both
majorities. Confirm completion with a new membership read. Look for
one applied list with A, B, C and D and no `target`. If the caller lost
the reply, do this before asking for another change.

## Change leaders

Once D is a caught-up voter, `TransferLeadership` can ask it to campaign.
A current-term refusal ends the transfer and lets proposals resume. If
you just want to pause new data locally, use `SetReadOnly`.

To adjust when an election starts, use `SetElectionTiming` for the timers
or `ScheduleCampaign` to request one pre-vote on a follower as well.

A nonzero `voter_holdoff_ms` delays votes, pre-votes, and campaigns after
open or authorized leader contact. A refusal during the wait leaves term
and vote alone. Even a transfer can't skip the wait, so transferring to
another voter returns `operation_not_supported`. Holdoff alone grants
[no read lease](./reads.md#leader-leases).
