---
sidebar_label: Client histories
---

# I wrote Steve. I read Shirley. Is Raft broken?

```text
Ada:  write Steve  [-------ok]
Ada:  read                         [------Shirley]
Bo:   write Shirley         [-----------------------timeout]
```

Can you make a single-threaded program print those results?

```text
write Steve
write Shirley
read            → Shirley
```

Sure. Bo lost a reply. Now slide the **start** of Bo's write past the
**end** of Ada's read. Same answers. Same timeout. Suddenly impossible,
assuming Shirley wasn't there already.

That's the game of linearizability. Find **one** execution that explains
every answer and respects calls that didn't overlap.

## Build the execution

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
A retry is a separate invocation here. [Receipts](../recipes/versioned-value.md)
are an application rule.

## What if the read didn't add an entry?

[Fresh reads](./fresh-reads.md) can share an index even when one finishes
before the next starts. [FreshClient][fresh-client] gives them IDs.
[FreshSchedule][fresh-schedule] puts them after the write they saw.
[FreshOrder][fresh-order] proves `Fresh.Reached.linearizable`.

Both theorems use fixed voters and a pure state machine. The simulator
[checks actual answers](/compat/braft/simulation) from all three read
paths, including leases. A good run checks one history.

[application]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Application.lean
[state-machine-safety]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/StateMachineSafety.lean
[client-model]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Client.lean
[commit-point]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/CommitPoint.lean
[observation-order]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/ObservationOrder.lean
[client-history]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/ClientHistory.lean
[sequential-client]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/SequentialClient.lean
[linearizability]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/ClientLinearizability.lean
[fresh-client]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/FreshClient.lean
[fresh-schedule]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/FreshSchedule.lean
[fresh-order]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/FreshOrder.lean
