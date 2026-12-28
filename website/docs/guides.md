---
sidebar_label: Protocol guides
description: Choose a QuorumKit implementation by the result you need and the failures your group can survive.
---

# Protocol guides

Choose a protocol by what the replicas need to agree on and which
failures you expect.

- **[Raft](./raft/index.md)** orders commands in a replicated log.
  Use it for a service that needs to [change its voters](./raft/changing-voters.md).
- **[Paxos](./paxos/index.md)** chooses one value or a sequence of values.
  In a fixed group, you can [choose which voters must answer](./paxos/grid.md)
  to take over or finish a write.
- **[ABD](./abd/index.md)** lets readers and writers share one value.
  Use it when each write replaces the whole value.
- **[Zab](./zab/index.md)** delivers a primary's changes in order.
  Run the broadcast phase of one epoch in Lean.
- **[BPCon](./bpcon/index.md)** gives the caller a signed receipt for
  one decision. With four voters, one can lie. The native examples need
  the [OpenSSL build](./how-to/build-and-test.md#check-a-signed-decision).
- **[SWIM](./swim/index.md)** asks a neighbor to try a silent printer.
  Run the probe in Lean and check when the observer reports a miss.

## What can I run?

The Raft, Paxos and ABD examples allow crashes. They rely on honest
peers, authenticated messages and the latest saved state after a restart.
[Choose a language](./api/index.md) for setup. In each protocol guide,
look under **Examples** for programs and **Proofs** for what Lean checks.

[Fast Paxos](./paxos/fast.md) lets customers propose directly.
[Ring Paxos](./paxos/ring.md) passes the proposal along a path. Both
implementations run one drawing. The [comparison guide](./protocols/index.md)
also covers designs you can study in the papers.

## Who owns the next append?

[Route an order](./storage/ring.md), [seal the log](./storage/seal.md)
and [follow the receipt through a split](./storage/shop.md). Replay the
shop offline and check the [evidence for each claim](./storage/evidence.md).

## Combining protocols

[Run one state machine on Raft and Paxos](./java/two-tills.md). Then
[add an ABD register at checkout](./recipes/combining-protocols.md).
If the name on the sign changes during a sale, what goes on the receipt?
