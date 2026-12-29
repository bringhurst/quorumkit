---
slug: /raft
sidebar_label: Raft
description: Use Raft to order commands across replicas. See how one vote protects a correction after a crash.
---

# Raft

Raft replicates a log of commands across servers. Use it when every
server must apply updates in the same order, even if the leader fails
halfway through an update.

In a fixed group, a majority of voters elects a leader. The leader
appends each command to its log and sends it to the other voters.
Once a majority has saved an entry from the leader's term, the leader
can commit the log through that entry. Every later leader must have
those entries.

## How does Raft remember Steve?

The National Goose Registry has received a complaint from Dave.
According to file 1042, he's a goose.

Dave inspected the goose. His name belongs in the next box.

Alice [corrects the name](../api/index.md) to Steve. The leader at the
north office and the computer at the front desk save the change in
term 8. The leader commits it, replies to Alice and loses power.

The only computer that still lists Dave as a goose starts an election.

You're at the front desk. The ferry office wants your vote in term 9.
All three logs agree through index 6. Here are the two you can still see:

| Voter | Last term | Last index | Name on file |
| --- | ---: | ---: | --- |
| B, front desk | 8 | 7 | Steve |
| C, ferry office | 8 | 6 | Dave |

Would you vote for the ferry office?

B compares the last terms first. They're equal, so the index settles it.
The ferry office is one entry behind. With the north office (A) down,
there's nobody else to give C a second vote. [Run the comparison in
Lean](./first-vote.md#what-did-the-ferry-miss). What if the front desk
stands in the next term? C can vote for B, and the correction survives.

Try giving C a **shorter** log that ends in a **later** term.
[Which log wins the comparison?](./elections.md#follow-a-ballot-in-lean)

## Follow one vote

Start with [the request that reaches B](./architecture-overview.md).
The host knows who sent it. The driver knows what B saved on disk.
[Run the voting rule in Lean](./first-vote.md) to see what B can promise.
Then [cut the power](../explanation/testing-architecture.md#who-gets-bs-vote)
between the decision and the reply.

Try reversing the write and the reply on paper. Let B answer before
saving its vote. After a crash, what would stop B from voting twice in
one term?

## Follow one correction {#follow-one-receipt}

Will Alice's correction survive the next hundred elections?
Take [the bet at index 7](./raft-proof-guide.md) and try to commit a
different name there. You can [delay a reply](./commit.md),
[throw away part of a log](./snapshots.md) or even
[replace all three voters](./changing-voters.md).

The argument starts with a fact about [counting votes][majority]. It
ends with a promise about [committed lists][agreement]. Line up any two
such lists. Wherever both have an entry, the entries agree, right down
to the command. [Raft's proof][commit] connects those two facts using
what each leader could have learned from earlier terms.

## Coordination

Use a Raft log to decide who owns a shared resource. Start with a
[versioned value](../recipes/versioned-value.md). In Java, [check two
versions together](../java/cover.md) before approving a print job.

What if a worker loses contact and keeps sending jobs? [Give the printer
a way to refuse old work](../recipes/fenced-work.md), then [hand the
printer to a new worker](../java/printer.md).

## Find the code

| Question | Start here |
| --- | --- |
| What can one replica do next? | [Local decisions][rules] in `QuorumKit.Raft` |
| What can a proof know about earlier steps? | [Cluster history][history] in `QuorumKit.Raft.History` |
| Can B vote twice after a restart? | [Recover a vote in C](./vote.md) |
| When does A become leader? | [Run an election in C++](../tutorials/first-replica.md) |
| How does a host ask for a decision? | [C and C++ transitions](../reference/transitions.md) |
| How far should a restarted voter replay? | [Wait for a log position in Rust](./rust-replay.md) |
| Who orders disk writes and replies? | [The C++ driver](../reference/library.md) |
| Can I run three voters in one process? | [Count fees in Python](./python-replay.md) or [lose the leader in Java](../java/lost-leader.md) |
| How do three processes talk? | [Follow a request between voters](./processes.md) |
| How do I reopen a store? | [Recover a Java snapshot and log](../java/restart.md) |
| Can two operators change the same list? | [Race two approvals in Java](../java/membership.md) |
| What if one computer runs three voters? | [Cut power to a shared host](../java/groups.md) |
| Which voters could move off one host? | [Plan a drain across three groups](../java/placement.md) |
| Which groups can still confirm their voters? | [Ask the leaders in Java](../java/fleet.md) |
| Can a learner restart during a move? | [Open D's disk before and after promotion](../java/learner.md) |
| When can the leader leave? | [Move a voter and check both changes](../java/move.md) |
| Can two groups move while the third has no quorum? | [Drain a host in Java](../java/window.md) |
| Who votes after a crash during a move? | [Check the journal against a fresh read](../java/review.md) |
| Can a stock braft peer join in? | [The braft adapter](/compat/braft/) |
| Can etcd recover both name changes? | [Rebuild the log in Lean](../how-to/build-and-test.md#recover-a-stock-etcd-log) |

For a second opinion on the election, compare [Raft, Viewstamped
Replication and Zab](../protocols/logs.md). Start the clock at the
instant A loses power. What does the next leader need to learn?

[majority]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Foundation/Majority.lean
[agreement]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Specification/ReplicatedLog.lean
[commit]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Commit/CommitAgreement.lean
[rules]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/Replica/Campaign.lean
[history]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Model.lean
