---
slug: /
sidebar_label: Start here
description: Find a runnable example, choose a protocol, build a service or test a change to QuorumKit.
---

# QuorumKit

QuorumKit is an experimental library for replicated state machines and
atomic registers. The examples run a shop where a dollar buys the
right to rename the Moon.

Ada buys *Steve*. The cashier sends a receipt and loses power. Can the
next cashier still find the sale?

## Run an example

[Choose a language](./api/index.md) for the code, setup commands and
expected output. Then [crash the leader](./java/lost-leader.md) and
ask a second cashier what the Moon is called.

## Where do you want to start?

- **[Protocol guides](./guides.md).** Choose Raft, Paxos, ABD or BPCon.
  Follow a decision from a running example to the proof in Lean.
- **[Applications](./applications.md).** Retry an order, hand over a
  printer or find out why a receipt took a second to arrive.
- **[Build and test](./how-to/build-and-test.md).** Build the SDK,
  interrupt a disk write, check the benchmarks and test a release.
- **[Compare protocols](./protocols/index.md).** Read the papers by
  asking what has to agree, who can fail and how work resumes.
- **[braft adapter](/compat/braft/).** Choose an adapter, replay a
  partition and rehearse a handoff with stock braft.
