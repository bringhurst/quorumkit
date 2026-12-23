---
sidebar_label: Replication and voters
---

# The second reply came first

You sent a follower entries 1–10 and 11–20. The second append succeeds.
Then the first one succeeds. How far has the follower matched?

```text
after reply 2:  max( 0, 20) = 20
after reply 1:  max(20, 10) = 20
```

Raft checks the previous entry on each append. Accepting 11–20 means
entry 10 matched too. Count only through the end of the successful
request, even if the follower reports a longer log.

## Fill the pipe

| `DriverOptions` | What runs out first? |
| --- | --- |
| `max_append_flights` | Outstanding data requests per follower. Default 1. |
| `max_pending_append_entries` | Entries across those calls. Zero leaves this off. |
| `max_entries_per_append` | Entries in one batch. Default 128. |
| `append_bytes_target` | Finish the batch once data reaches this size. One entry can take it over. Zero disables it. |
| `max_bytes_per_append` | Hard cap on data and voter ID bytes per batch. Default 64 MiB. |

`Submit` rejects oversized data before writing. `ChangeVoters` checks both
configuration records before catch-up. Leave room for old records on reopen.

On a gap, drain calls and probe from the last known match. Report timeouts
to `Complete` or you'll wait forever. Probes, heartbeats, and snapshot
installs each run alone on that stream.

`last_append_send_ms` reports the newest send with a current-term reply.
`Complete` uses queue time unless you pass transport send time. Use one
clock for reporting. Raft timers use the driver's event clock.

## Add a voter

Wait for outstanding entries to commit. Otherwise `ChangeVoters` returns
`operation_in_progress`. It catches up learners before writing the
[joint and final entries](../explanation/changing-voters.md).
`CancelVoterCatchup` works only before the joint entry.

- `voter_catchup_margin` is how many entries a confirmed learner may trail.
  Zero requires the tip. It must always match through the snapshot base.
- `voter_catchup_timeout_ms = 0` uses the current election timeout.
  `renew_voter_catchup` renews while **every** lagging learner answers
  replication requests within the election window.
- Tick on time. The first tick after the joint write opens a new election
  window for quorum contact. Commit still needs both majorities.

## Change leaders

`SetElectionTiming` adjusts the timers. `ScheduleCampaign` also requests
one pre-vote on a follower. `TransferLeadership` asks a caught-up voter
to campaign. A current-term refusal ends the transfer and lets proposals
resume. `SetReadOnly` pauses new data locally.

A nonzero `voter_holdoff_ms` delays votes, pre-votes, and campaigns after
open or authorized leader contact. A refusal during the wait leaves term
and vote alone. Even a transfer can't skip the wait, so transferring to
another voter returns `operation_not_supported`. Holdoff alone grants
[no read lease](./reads.md#leader-leases).
