---
slug: /api
sidebar_label: Language APIs
description: Run your first QuorumKit program in C, C++, Java, Python or Rust. Each guide includes the code, build commands and expected output.
---

# Language APIs

Pick a language and run one Raft voter on your machine. Then start
three processes and see when each voter learns the sale committed.
Each guide includes setup, both programs and their output.

- [**C: Apply a rename.**](./c.md) Check when each voter can change its sign.
- [**C++: Elect a leader.**](../tutorials/first-replica.md) Submit an order and find it in the log.
- [**Java: Change the Moon's name.**](../java/first-order.md) Return the old name on each receipt.
- [**Python: Update three signs.**](../raft/python.md) Find out when each cashier sees the new name.
- [**Rust: Give each voter a sign.**](../raft/rust.md) Borrow a command and keep its name.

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
