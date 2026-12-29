---
slug: /protocols
sidebar_label: Compare protocols
description: A taxonomy of quorum protocols, consensus, replication, failure detection and termination detection. Start with the promise you want to make.
---

# What do we need to agree on?

Three computers run the National Goose Registry. The north office and
the front desk both report *Steve*. The ferry office hasn't answered.

Can we go home?

- **Did Steve win the cover drawing?** Check the ballot numbers. Two
  votes for the same proposal settle it in classic Paxos with three voters.
- **Is Steve still on the board?** A and B might be repeating yesterday's
  answer. When did we ask? How did they read the board?
- **Has C stopped?** The ferry office might be filing applications on
  the other side of a broken link.
- **Has every page reached the press?** C might have sent B a print job
  that's still on the wire.

Use this page to compare the papers. For code you can run, start with
the [protocol guides](../guides.md).

## Pick a promise

| What must the Registry get right? | What to look up |
| --- | --- |
| Pick one winner from the entries in a drawing. | **Single-decree consensus.** [Classic and Flexible Paxos](./quorums.md#one-drawing) |
| Let people read and change the sign as if there were one copy. | **Atomic registers.** [ABD, RAMBO and CASPaxos](./quorums.md#one-sign) |
| Keep every correction in order when a new leader takes over. | **Replicated logs.** [Raft, Multi-Paxos and Viewstamped Replication](./logs.md) |
| Deliver each page before the corrections that depend on it. | **Primary-order atomic broadcast.** [Zab](./logs.md#the-printer) |
| Charge the fee and reserve the berth together. | **Atomic commit.** [Two-phase commit and Paxos Commit](./logs.md#two-tills) |
| Let unrelated edits proceed in different orders. | **Commutativity and dependencies.** [Generalized Paxos, EPaxos and relatives](./paxos.md#which-corrections-conflict) |
| Collect corrections. Do we need comparable answers now or convergence later? | **Partial orders.** [Lattice agreement and CRDTs](./quorums.md#corrections) |
| Agree even if a desk signs two winning tickets. | **Byzantine agreement.** [BPCon](../bpcon/index.md), [PBFT, HotStuff and other trust models](./faults.md) |
| Notice when C stops answering. Decide who belongs. | **Failure detection and membership.** [SWIM, Lifeguard and Rapid](./membership.md) |
| Account for every last print job before closing. | **Termination detection.** [Dijkstra's ring, Safra's counters and other approaches](./termination.md) |

## Read a paper in five questions

A **quorum** is a set of participants whose replies suffice for a
particular step. The step matters. A set that can accept a proposal might
be too small to recover one. Some of the protocols in this guide don't
use quorums at all.

Try filling out this card for a paper you like. Here's ours for
[Raft with a fixed set of voters](https://raft.github.io/raft.pdf).

| Question | One possible answer |
| --- | --- |
| **What must agree?** | The command at every committed log index. Followers can be behind. |
| **What can fail?** | Peers can crash and restart with durable state. Packets can go missing, arrive late or arrive twice. Peers follow the rules. |
| **Whose votes count?** | A majority elects a leader. A majority matching an entry from the leader's term lets it commit through that entry. |
| **What carries the decision forward?** | A voter remembers its term, vote and log. The election rule and log repair protect the committed prefix. |
| **What lets work resume?** | A majority needs to stay up and communicate well enough, long enough, to elect and keep a leader. |

We make no assumptions about the behavior of geese.

The first four questions help us argue about **safety**. Could two
applicants ever get conflicting receipts? The last asks about **progress**.
Could we spend the rest of our lives waiting for a receipt? A proof of
one leaves the other question open.

When a paper says *consensus*, look for three claims. **Agreement** rules
out conflicting decisions. **Validity** restricts what can win. If nobody
proposed *Steve*, the drawing cannot choose him. **Termination**
says who eventually decides and under what conditions. That last word
will mean something else when we [close the submissions desk](./termination.md).

## Compare one rule at a time

Try three designs on A, B and C. Pull C's network cable and see what
A and B can still learn.

| Operation | What are we looking for? | What if C never answers? |
| --- | --- | --- |
| [An ABD read](./quorums.md#one-sign) | A version to write back. | A majority can finish both steps without C. |
| [A SWIM probe](./membership.md) | A way to reach C, perhaps through B. | A can suspect C. A and B may disagree about it. |
| [A tour of Safra's ring](./termination.md#put-the-drawing-in-the-mail) | Every worker and every letter in transit. | The tour stalls. Skipping C could hide a print job. |

Start with [five computers and a drawing](./quorums.md). To see how
one rule changes a protocol, try the [Raft variants](../raft/reading-list.md)
or [the Paxos family](./paxos.md). Can you find two papers that put
computers in a ring for completely different reasons?

For a longer comparison, van Renesse, Schiper and Schneider's
[*Vive la différence!*](https://arxiv.org/abs/1309.5671) follows Paxos,
Viewstamped Replication and Zab from a common specification down to
concrete steps. To see where our Raft proofs start and stop, follow
[one correction through the Lean model](../raft/raft-proof-guide.md).
