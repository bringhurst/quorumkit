---
sidebar_label: The driver loop
---

# A Raft server that just sits there

Link `QuorumKit::QuorumKit`, include `quorumkit/driver.hpp`, call
`Driver::Open`, and wait a minute.

Nothing happened? Good. You haven't told it a minute went by.

## Replica events

One thread owns a driver. Your event loop gives it nondecreasing times
from a monotonic clock, in milliseconds. Here's the whole conversation:

```text
                   timer due → Tick
         authenticated packet → ReceiveVote / ReceiveAppend / ReceiveTransfer
               client command → Submit
      reply, timeout, failure → Complete

            after each event → TakeRequests → send each one
                            → NextDeadline → arm the timer if there's a deadline
```

`Tick` drives elections, heartbeats, quorum checks, and timeouts. On a
quiet network, the timer may be the only thing that gets another event
into the loop.

Keep the original token with each outbound call. Pass it unchanged to
`Complete`, with a reply or `nullptr` on failure or timeout. The first
completion consumes a vote or pre-vote ticket, even on failure. A reopened
driver ignores the previous driver's tokens.

Use the same stable peer IDs in `ReplicaConfig`, voter lists, and request
headers. Map them to addresses in the transport. Moving a peer to a new
address doesn't earn it another vote.

## When can I tell the client?

Give `Submit` the term you expect. `Appended` means “on my disk.” Use it
to register the pending call. Apply can run before `Submit` returns!

Reply after the matching command **applies locally**. A new leader can
replace an uncommitted proposal. A failed call can also leave a write
behind. [Save a receipt](../recipes/versioned-value.md) before you trust
a retry.

Callbacks and ordinary storage calls run on the driver thread. Never
throw or call back into the driver from either one.

## Linearizable reads

[Choose a read protocol](./reads.md). `GetView` tells you the role, term,
known leader, voters, snapshot, commit, apply, and leader-side replication
progress. The leader you see there may already have lost the election.

### Leader leases

[Check the clock requirements](./reads.md#leader-leases) before enabling
local reads. Leases are off by default.

## Storage and recovery

`Open` needs a [durable store and an application](./storage.md). Use
`Startup::following_changed` to learn who you're following before apply.
An empty value clears the leader. The host handles failure and stop.

### Follower append on a storage worker

`PrepareAppend` and `CompleteAppend` let a worker handle disk I/O.
[Pause the replica while it works](./storage.md#move-an-append-to-a-worker).

### Snapshots

[Capture or install an image](./storage.md#snapshots) before throwing
away log entries. For slow followers see [replication](./replication.md).

## Low-level interfaces

Writing your own driver? [Call Lean from C or C++](./transitions.md).
