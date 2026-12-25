---
slug: /protocols
sidebar_label: Compare protocols
description: A taxonomy of quorum protocols, consensus, replication, failure detection and termination detection. Start with the promise you want to make.
---

# What do we need to agree on?

Three computers run the Moon shop. A and B say *Steve*. That's the
name Ada picked. C hasn't answered. Can we go home?

It depends what we asked them.

- **Did Ada win the drawing?** If A and B both accepted her entry in
  the same classic Paxos ballot, a majority has chosen it.
- **Is Steve still on the sign?** A and B might be repeating yesterday's
  answer. We'd like to know when we asked and how they read the sign.
- **Is C dead?** It might be taking orders on the other side of a
  broken link.
- **Have we printed every receipt?** C might have sent B a print job
  that's still on the wire.

Counting to two only gets us so far.

This is a field guide to the papers. To run the rules in QuorumKit,
try [a Raft election](../raft/index.md), [a Paxos drawing](../paxos/index.md)
or [an ABD read](../abd/index.md). What if B can lie about its vote?
[Print a BPCon receipt](../bpcon/index.md) with four voters.

## Pick a promise

| What must the shop get right? | What to look up |
| --- | --- |
| Pick one winner from the entries in a drawing. | **Single-decree consensus.** [Classic and Flexible Paxos](./quorums.md#one-drawing) |
| Let people read and change the sign as if there were one copy. | **Atomic registers.** [ABD, RAMBO and CASPaxos](./quorums.md#one-sign) |
| Preserve every sale in order when a new cashier takes over. | **Replicated logs.** [Raft, Multi-Paxos and Viewstamped Replication](./logs.md) |
| Deliver each page before the corrections that depend on it. | **Primary-order atomic broadcast.** [Zab](./logs.md#the-printer) |
| Charge Ada only if the warehouse can complete the sale. | **Atomic commit.** [Two-phase commit and Paxos Commit](./logs.md#two-tills) |
| Let unrelated sales proceed in different orders. | **Commutativity and dependencies.** [Generalized Paxos, EPaxos and relatives](./paxos.md#which-orders-conflict) |
| Collect corrections. Do we need comparable answers now or convergence later? | **Partial orders.** [Lattice agreement and CRDTs](./quorums.md#corrections) |
| Agree even if a cashier signs two winning tickets. | **Byzantine agreement.** [BPCon](../bpcon/index.md), [PBFT, HotStuff and other trust models](./faults.md) |
| Notice when C stops answering. Decide who belongs. | **Failure detection and membership.** [SWIM, Lifeguard and Rapid](./membership.md) |
| Account for every last print job before closing. | **Termination detection.** [Dijkstra's ring, Safra's counters and other approaches](./termination.md) |

## Read a paper in five questions

A **quorum** is a set of participants whose replies suffice for a
particular step. The step matters. A set that can accept an order might
be too small to recover one. Some of the protocols in this guide don't
use quorums at all.

Try filling out this card for a paper you like. Here's ours for
[Raft with a fixed set of voters](https://raft.github.io/raft.pdf).

| Question | One possible answer |
| --- | --- |
| **What must agree?** | The command at every committed log index. Followers can be behind. |
| **What can fail?** | Peers can crash and restart with durable state. Packets can go missing, arrive late or arrive twice. Peers follow the rules. |
| **Whose evidence counts?** | A majority elects a leader. A majority matching an entry from the leader's term lets it commit through that entry. |
| **What carries the decision forward?** | A voter remembers its term, vote and log. The election rule and log repair protect the committed prefix. |
| **What lets work resume?** | A majority needs to stay up and communicate well enough, long enough, to elect and keep a leader. |

The first four questions help us argue about **safety**. Could two
customers ever get conflicting receipts? The last asks about **progress**.
Could we spend the rest of our lives waiting for a receipt? A proof of
one leaves the other question open.

When a paper says *consensus*, look for three claims. **Agreement** rules
out conflicting decisions. **Validity** restricts what can win. A protocol
that always returns *Steve* needs disqualifying somehow. **Termination**
says who eventually decides and under what conditions. That last word
will mean something else when we [close the print shop](./termination.md).

## Compare one rule at a time

Try three designs on A, B and C. Pull C's network cable and see what
A and B can still learn.

| Operation | What are we looking for? | What if C never answers? |
| --- | --- | --- |
| [An ABD read](./quorums.md#one-sign) | A version to write back. | A majority can finish both steps without C. |
| [A SWIM probe](./membership.md) | A way to reach C, perhaps through B. | A can suspect C. A and B may disagree about it. |
| [A tour of Safra's ring](./termination.md#put-the-drawing-in-the-mail) | Evidence about every worker and the mail between them. | The tour stalls. Skipping C could hide a print job. |

Start with [five computers and a drawing](./quorums.md). If you already
know Paxos, jump to [the variants](./paxos.md). Try to find two papers
that put computers in a ring for completely different reasons.

For a longer comparison, van Renesse, Schiper and Schneider's
[*Vive la différence!*](https://arxiv.org/abs/1309.5671) follows Paxos,
Viewstamped Replication and Zab from a common specification down to
concrete steps. To see where our Raft proofs start and stop, follow
[one sale through the Lean model](../raft/raft-proof-guide.md).
