---
slug: /explanation/client-history
sidebar_label: Client histories
---

# I wrote Steve. I read Shirley. Is Raft broken?

The National Goose Registry tells Alice that her correction to Steve
committed at index 7. She reads the name back and gets Shirley.

Before you declare [the bet](./raft-proof-guide.md) lost, look at Bob's
laptop. Here are all the calls that afternoon. Each pair of brackets
runs from sending a request to getting an answer or giving up.

```text
Alice: write Steve    [-------ok]
Alice: read                             [------Shirley]
Bob:   write Shirley         [-----------------------timeout]
```

Can you make a single-threaded program print those results?

```text
write Steve
write Shirley
read            → Shirley
```

Bob's write overlaps Alice's read. Suppose it committed at **8** and
Bob lost the reply. That explains Shirley and leaves Steve at 7.

Now slide the **start** of Bob's write past the **end** of Alice's read.
Keep every answer the same. To make this work, the Registry would have
to know which name Bob was going to file before he asked.

That's the game of linearizability. Find **one** execution that explains
every answer and respects the order of calls that didn't overlap.

## Build the execution

Three calls fit on a scrap of paper. How do we find an order for a year
of corrections? Keep the voters fixed and start with reads that append
a barrier. That puts both writes and reads in the log.

1. [Apply][application] the next committed command. A restart can forget
   the cursor. [State machine safety][state-machine-safety] says replay
   sees the same command at each index. Same initial state plus deterministic
   transitions gives the same value. Take care with external side effects.
2. Give each [invocation][client-model] a slot. Attach a submitted
   proposal by term and index. “Steve” might occur twice. A new term can
   even replace a proposal at the same index. Matching text isn't enough.
3. Find the [first commit][commit-point] through each observed index.
   [Observation order][observation-order] puts a new proposal past what
   was committed at invocation. The [reply history][client-history]
   connects that point to the caller's interval.
4. [Walk the log][sequential-client]. Put each committed write before
   reads that saw its index. Break ties between reads in invocation order.
   Include committed writes whose replies disappeared. Omit unanswered
   reads and writes that never committed.

`Reached.linearizable` gives the [result for barrier reads][linearizability].
A retry is a separate invocation here. The application decides how to
[save the result](../recipes/versioned-value.md) for a retry.

## What if the read didn't add an entry?

Suppose Alice asks twice and nobody edits the file in between. With
[fresh quorum reads](./fresh-reads.md), both calls can observe index 8
even if she waits for the first answer before asking again. We can't
use 8 as the name of the read. [FreshClient][fresh-client] gives each
call its own ID. [FreshSchedule][fresh-schedule] puts them after the
write they saw, and [FreshOrder][fresh-order] proves
`Fresh.Reached.linearizable`.

Both theorems use fixed voters and a pure state machine. The simulator
[checks actual answers](/compat/braft/simulation) from all three read
paths, including leases. A good run checks one history.

We've given Alice's second call a new ID. Does it also need a new
[reply from a voter](./fresh-reads.md)?

[application]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Application/Model.lean
[state-machine-safety]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Application/StateMachineSafety.lean
[client-model]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Client/Model.lean
[commit-point]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Commit/CommitPoint.lean
[observation-order]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Read/ObservationOrder.lean
[client-history]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Client/ClientHistory.lean
[sequential-client]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Client/SequentialClient.lean
[linearizability]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Client/ClientLinearizability.lean
[fresh-client]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Client/FreshClient.lean
[fresh-schedule]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Client/FreshSchedule.lean
[fresh-order]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Client/FreshOrder.lean
