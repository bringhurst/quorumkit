---
sidebar_label: Protocol guides
description: Choose a QuorumKit implementation by the result you need and the failures your group can survive.
---

# Protocol guides

Ada buys the last telescope. The cashier loses power. What should the
next cashier be able to tell Bo?

- **[Raft](./raft/index.md).** Which orders went through? Replicate an
  ordered log. A majority elects the next leader. Start here for a
  service that needs to [change its voters](./raft/changing-voters.md).
- **[Paxos](./paxos/index.md).** Who won the telescope? Decide one
  slot or use a log of slots. Choose which voters must answer to
  [take over or finish a sale](./paxos/grid.md). The group stays fixed.
- **[ABD](./abd/index.md).** Which name is on the sign now? Read or
  replace one value. Two writers can both succeed. Use a log if the
  sale depends on how many telescopes are left.
- **[BPCon](./bpcon/index.md).** Can Bo check the winner himself?
  Collect a signed receipt for one drawing. With four voters, one can
  lie. The native examples need the [OpenSSL build](./how-to/build-and-test.md#check-a-signed-decision).

## What can I run?

The Raft, Paxos and ABD examples allow crashes. They rely on honest
peers, authenticated messages and the latest saved state after a restart.
Each guide starts with one decision. Follow **Examples** for the host
code or **Proofs** for what Lean checks. Check the assumptions before
using a result from one guide in another.

[Fast Paxos](./paxos/fast.md) lets customers propose directly.
[Ring Paxos](./paxos/ring.md) passes the proposal along a path. Both
implementations run one drawing. The [comparison guide](./protocols/index.md)
also covers designs you can study in the papers.

Already know what you want to run? [Choose a language](./api/index.md).
To use the same shop on two logs, [open two tills](./java/two-tills.md).
