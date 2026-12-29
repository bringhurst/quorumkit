---
slug: /api
sidebar_label: Language APIs
description: Run your first QuorumKit program in C, C++, Java, Python or Rust. Each guide includes the code, build commands and expected output.
---

# Language APIs

Rename the Moon *Steve* with Raft. Each guide runs the same two examples:

1. Start one voter. Submit the rename and print the name before and after the change.
2. Start three voters in separate processes. Submit the rename to the leader and check that all three print *Steve*.

Choose a language for setup, code and expected output:

[**C**](./c.md) · [**C++**](../tutorials/first-replica.md) · [**Java**](../java/first-order.md) · [**Python**](../raft/python.md) · [**Rust**](../raft/rust.md)

Start from [a QuorumKit checkout](https://github.com/bringhurst/quorumkit).
Build the language package and native libraries from the same revision.
The examples run on Linux and macOS.

## What can I build next?

[Choose a protocol](../guides.md) for the guarantee your shop needs.
All five languages can host a Raft voter, [add and remove live voters](../raft/processes.md#give-b-a-vote),
run a Raft simulation and drive an ABD register. Raft derives each
majority from its voter list. ABD, Paxos and BPCon use fixed groups.
C, C++ and Java also cover Paxos and BPCon.
Run a SWIM detector on your own event loop in [C](../swim/c.md),
[C++](../swim/cpp.md), [Java](../java/probe.md), [Python](../swim/python.md)
or [Rust](../swim/rust.md).
[Pass the same register
between all five languages](../abd/index.md#can-rust-reopen-a-sign-last-used-by-c).

Ready to connect the pieces? [Build a checkout](../recipes/combining-protocols.md)
or [test a crash](../explanation/testing-architecture.md).
