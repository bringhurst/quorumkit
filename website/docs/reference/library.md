---
sidebar_label: The driver loop
---

# A Raft server that just sits there

Open three drivers with `Driver::Open`, one each for A, B, and C. Wait
an entire minute. Who won the election?

Nobody. You haven't told any of them a minute went by.

In the [one-voter shop](../tutorials/first-replica.md) we jumped straight
to A's first deadline and called `Tick`. Now A needs B's vote. Somebody
has to deliver the question, bring back the answer, and notice if the
answer never arrives. That's your event loop.

## Replica events

Link `QuorumKit::Raft` and include `quorumkit/raft/driver.hpp`.
Start with `quorumkit::raft::Driver::Open`. Give
each driver one owning thread. Every time that thread delivers an event,
give the driver a nondecreasing time in milliseconds from a monotonic
clock.

```text
                   timer due → Tick
         authenticated packet → ReceiveVote / ReceiveAppend / ReceiveTransfer
               client command → Submit
      reply, timeout, failure → Complete

            after each event → TakeRequests → send each one
                            → NextDeadline → arm the timer if there's a deadline
```

Follow one vote around the loop. A's timer fires. `Tick` runs and
`TakeRequests` hands you the outgoing requests. To get one to B, look
up B's stable peer ID in your transport's address book. Use that same
ID in `ReplicaConfig`, voter lists, and request headers. Moving B to a
new address doesn't earn it another vote.

A first asks whether B would vote for it. This preliminary **pre-vote**
lets A test the waters without starting a new term. Both the pre-vote
and the real ballot take the same trip through your loop.

Keep each request's token at A. When B's `ReceiveVote` produces a reply,
return it to A's thread and call `Complete` with that original token.
On failure or timeout pass `nullptr`. The first completion consumes a
vote or pre-vote ticket even on failure. A reopened driver ignores its
predecessor's tokens.

A reply can produce more work. For instance, the deciding vote lets A
send out its opening no-op. That's why the last two lines of the loop
run after **every** event. Even on a silent network, `Tick` has work to
do: heartbeats, quorum checks, timeouts, and eventually another election.

## When can I tell the client?

Once A is ready to lead, give `Submit` the term you expect and Ada's
order. The order passes two landmarks on the way to her receipt.

1. **Appended.** The entry is on A's disk. Use the `Appended` callback
   to register the pending call. Waiting for `Submit` to return can be
   too late, as we saw in the one-voter shop.
2. **Applied.** Raft has committed the entry and your application has
   processed it. Reply to Ada after the matching command applies locally.

Until the entry commits, a new leader might replace the proposal.
Even a failed call can leave a write behind. If Ada asks again, you'll need a
[saved receipt](../recipes/versioned-value.md) to tell her what happened.

Callbacks and ordinary storage calls run on the driver thread. Never
throw or call back into the driver from either one.

## Linearizable reads

A receipt tells Ada what she bought. What if she wants to know the
Moon's name **now**? `GetView` shows the local role, term, known leader,
voters, snapshot, commit, apply, and leader-side replication progress.
A might have lost an election without hearing about it. Use a
[read protocol](./reads.md) before answering her.

### Leader leases

Could you answer a new read with replies you received **before** the
question arrived? A lease lets you do that for a short time. It's off
by default because [every voter's clock matters](./reads.md#leader-leases).

## Storage and recovery

The promises behind both reads and writes have to survive a restart.
To remember votes and orders, `Open` needs a [durable store
and an application](./storage.md). `Startup::following_changed` tells
the application who it's following before apply. An empty value clears
the leader. The host handles failure and stop.

### Follower append on a storage worker

If B's disk is slow, `PrepareAppend` and `CompleteAppend` let a worker
do the write. [Pause B while it works](./storage.md#move-an-append-to-a-worker).
The thread can use that time to serve other replicas.

### Snapshots

If B's disk is filling up, [capture or install an image](./storage.md#snapshots)
before throwing away log entries. That changes [how a lagging peer
catches up](./replication.md).

## Low-level interfaces

You can also [call Lean from C or C++](./transitions.md) and build your
own driver. The vote still has to reach disk before the reply goes out.
Let's see what that promise costs when the disk reports an error.
