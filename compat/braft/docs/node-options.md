---
sidebar_label: Node flags
---

# Set the limit to 100. Send 101.

Did you find a bug? Depends which limit you set.

## Replication

The shim reads these positive flags on open:

| Flag | What it measures |
| --- | --- |
| `raft_max_body_size` | Stop filling a batch **after** reaching this attachment size. One entry can cross it. The adapter's 64 MiB payload limit still applies. |
| `raft_max_entries_size` | Total outstanding entries per follower |
| `raft_max_parallel_append_entries_rpc_num` | Outstanding data requests per follower. Default 1. |
| `raft_max_segment_size` | Log segment rotation threshold |

Heartbeats and snapshots wait for outstanding appends. Each stock
success confirms through its own request's last entry. An older reply
can't move a [match backwards](/docs/reference/replication).

## Elections

Set `raft_election_heartbeat_factor` (at least 2) and
`raft_max_election_delay_ms` (zero disables jitter) consistently before
open. The shim reads them again when adjusting election timing.

`reset_election_timeout_ms` changes local election and heartbeat timers
without campaigning. One argument preserves timeout plus clock drift.
Two arguments ignore invalid timing. `vote` adjusts a follower within
that budget and schedules one pre-vote. You still need a majority.

Keep `raft_enable_leader_lease=false`. The vote codec preserves optional
disruption and lease fields. Transfer preserves `old_leader_stepped_down`.
Those fields don't decide elections.

## Learners

`NodeOptions::catchup_timeout_ms = 0` uses the election timeout. The shim
renews while every lagging learner answers a request sent within the
current election timeout. `NodeOptions::catchup_margin` permits a lag of
1,000 entries by stock default. Zero requires the tip. Every new voter
must confirm through the snapshot base. Drain the log before the joint
entry. Commit still needs both majorities.

## Read-only mode

`enter_readonly_mode` and `leave_readonly_mode` set a local flag. Reopen
clears it. A follower reports it on heartbeats. The leader finishes
accepted entries, then stops sending new data there. Heartbeats, images,
and configuration records continue in order. A read-only leader, or one
without a writable majority on either required side, returns `EREADONLY`
for new data.
