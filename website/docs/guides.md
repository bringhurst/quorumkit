---
sidebar_label: Protocol guides
description: Choose a QuorumKit implementation by the result you need and the failures your group can survive.
---

# Protocol guides

The National Goose Registry can change the name on a noticeboard as
often as it likes. It can award tomorrow's inspection berth only once.
Which promise does your program need to make?

- **[Raft](./raft/index.md)** orders commands in a replicated log.
  Use it for a service that needs to [change its voters](./raft/changing-voters.md).
- **[Paxos](./paxos/index.md)** picks one winner for the berth. A sequence
  of such decisions gives you a log. In a fixed group, you can [choose
  which voters must answer](./paxos/grid.md) to take over or finish a write.
- **[ABD](./abd/index.md)** lets readers and writers share one value,
  such as the name on the board. Each write replaces the whole value.
- **[Zab](./zab/index.md)** delivers a primary's changes in order.
  Run the broadcast phase of one epoch in Lean.
- **[BPCon](./bpcon/index.md)** gives the caller a signed receipt for
  one decision. With four voters, one can lie. The native examples need
  the [OpenSSL build](./how-to/build-and-test.md#check-a-signed-decision).
- **[SWIM](./swim/index.md)** asks a neighbor to try a silent printer.
  Check when the observer reports a miss. A missed reply alone gives
  the observer no authority to remove a voter.

## What can I run?

The Raft, Paxos and ABD examples allow crashes. They rely on honest
peers, authenticated messages and the latest saved state after a restart.
[Choose a language](./api/index.md) for setup. In each protocol guide,
look under **Examples** for programs and **Proofs** for what Lean checks.

[Fast Paxos](./paxos/fast.md) lets callers propose directly.
[Ring Paxos](./paxos/ring.md) passes the proposal along a path. Both
implementations run one drawing. The [comparison guide](./protocols/index.md)
also covers designs you can study in the papers.

## Who owns the next append?

A district boundary moves while Bob waits for a receipt. [Find the
right log](./storage/ring.md), [seal it](./storage/seal.md) and [follow
the receipt through a split](./storage/shop.md). What does the operator
need to [record for a replay](./storage/evidence.md)?

## Combining protocols

[Run the same fee book on Raft and Paxos](./java/two-tills.md). Then
[read the name from an ABD register](./recipes/combining-protocols.md).
If the board changes while Alice pays for a certified copy, which name
reaches the printer?
