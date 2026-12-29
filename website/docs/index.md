---
slug: /
sidebar_label: Start here
description: Build a replicated service, check a recorded history or try a new placement rule.
---

# QuorumKit

QuorumKit is a distributed systems toolkit for building reliable systems, verifying existing implementations and experimenting with new algorithms.

- **[Build a replicated service](./api/index.md).** Start three Raft voters,
  submit a command and [read the result after a change of leader](./java/lost-leader.md).
- **[Check an existing system](./storage/shop.md).** Replay a recorded history
  offline. Find out whether a write survived a crash and which records you
  need to prove it.
- **[Try a new algorithm](./storage/stores.md).** Change how replicas are
  placed. Count the writers and copies on each host.

The examples run a shop where a dollar buys the right to rename the Moon.
Ada buys *Steve*. The cashier sends a receipt and loses power. Can the next
cashier still find the sale?

## Follow the sale

- **[Protocol guides](./guides.md).** Choose Raft, Paxos, ABD or BPCon.
  Follow a decision from a running example to the proof in Lean.
  [Combine protocols](./recipes/combining-protocols.md) at checkout.
- **[Build and test](./how-to/build-and-test.md).** Build the SDK,
  interrupt a disk write, check the benchmarks and test a release.
- **[Compare protocols](./protocols/index.md).** Read the papers by
  asking what has to agree, who can fail and how work resumes.
- **[braft adapter](/compat/braft/).** Choose an adapter, replay a
  partition and rehearse a handoff with stock braft.
