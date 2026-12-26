---
slug: /api
sidebar_label: Language APIs
description: Run your first QuorumKit program in C, C++, Java, Python or Rust. Each guide includes the code, build commands and expected output.
---

# Language APIs

How do I run my first Raft group? Pick a language for a complete
example, build instructions and expected output.

- [**C: Apply a rename.**](./c.md) Check when each voter can change its sign.
- [**C++: Elect a leader.**](../tutorials/first-replica.md) Submit an order and find it in the log.
- [**Java: Change the Moon's name.**](../java/first-order.md) Return the old name on each receipt.
- [**Python: Crash the leader.**](../raft/python.md) Ask the next cashier for the total.
- [**Rust: Replay a sale.**](../raft/rust.md) Use a receipt to bring a voter up to date.

Start from [a QuorumKit checkout](https://github.com/bringhurst/quorumkit).
Build the language package and native libraries from the same revision.
The examples run on Linux and macOS.

## What can I build next?

[Choose a protocol](../guides.md) for the guarantee your shop needs.
C, C++ and Java cover Raft, Paxos, ABD and BPCon. Python and Rust
run Raft simulations and drive ABD registers. [Pass the same register
between all five languages](../abd/index.md#can-rust-reopen-a-sign-last-used-by-c).

Ready to connect the pieces? [Build a checkout](../applications.md)
or [test a crash](../explanation/testing-architecture.md).
