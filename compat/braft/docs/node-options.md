---
sidebar_label: Node flags
---

# Set the limit to 100. Send 101.

The north office is catching up. Alice set a limit of 100. The first
batch comes in at 101. Should she stop the rollout?

Check the unit. If she counted bytes, the last entry can put the
attachment over its target. If she counted entries in flight, check
`raft_max_entries_size`.

## Replication

The shim reads these positive flags on open:

| Flag | What it measures |
| --- | --- |
| `raft_max_body_size` | Stop filling a batch **after** reaching this attachment size. One entry can cross it. The adapter's 64 MiB payload limit still applies. |
| `raft_max_entries_size` | Total outstanding entries per follower |
| `raft_max_parallel_append_entries_rpc_num` | Outstanding data requests per follower. Default 1. |
| `raft_max_segment_size` | Log segment rotation threshold |

Raising the parallel request limit lets two batches travel together.
What if the second reply gets home first? Each stock success confirms
through its own request's last entry. An older reply can't move a
[match backwards](/docs/reference/replication). Heartbeats and snapshots
wait for outstanding appends.

## Elections

That wait matters because followers use silence to decide when to
start an election. Set `raft_election_heartbeat_factor` (at least 2) and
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

For a new peer, ask two questions. How long will the leader wait for
it, and how close must it get to the tip?

With `NodeOptions::catchup_timeout_ms = 0`, the leader uses the election
timeout. The shim renews while every lagging learner answers a request
sent within the current election timeout. If time runs out, the Node
closure gets `braft::ECATCHUP`.

The learner can also report a higher term. The shim steps down and
returns `EPERM`. Stock braft schedules the catch-up callback and the
term change on separate paths. The first to take the node lock decides
which error the caller sees: `braft::ECATCHUP` for catch-up or `EPERM`
for step-down. Read the voter list from the new leader before retrying.

`NodeOptions::catchup_margin` permits a lag of 1,000 entries by stock
default. Zero requires the tip. Even with a large margin, every new
voter must confirm through the snapshot base. Drain the log before the
joint entry. Commit still needs both majorities.

## Read-only mode

One reason a follower can fall behind is that it's asked the leader
to stop sending data. `enter_readonly_mode` and `leave_readonly_mode`
control a local flag. Reopen clears it. A follower reports the flag
on heartbeats. The leader finishes accepted entries, then stops sending
new data there. Heartbeats, images, and configuration records continue
in order. A read-only leader returns `EREADONLY` for new data. So does
a leader that lacks a writable majority on either required side.

[Shut down the voter](./stores.md) before moving its log. Who closes
the store?
