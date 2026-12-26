---
slug: /api
sidebar_label: Language APIs
description: Run your first QuorumKit program in C, C++, Java, Python or Rust. Each guide includes the code, build commands and expected output.
---

# Language APIs

How do I run my first Raft group? Pick a language for a complete
example, build instructions and expected output.

- [**C: Restart a voter.**](./c.md) Ask for a second vote in the same term.
- [**C++: Elect a leader.**](../tutorials/first-replica.md) Submit an order and find it in the log.
- [**Java: Change the Moon's name.**](../java/first-order.md) Return the old name on each receipt.
- [**Python: Crash the leader.**](../raft/python.md) Ask the next cashier for the total.
- [**Rust: Replay a sale.**](../raft/rust.md) Use a receipt to bring a voter up to date.

Start from [a QuorumKit checkout](https://github.com/bringhurst/quorumkit).
Build the language package and native libraries from the same revision.
The examples run on Linux and macOS.

## What can I build next?

- **A replicated log.** Drive [a Raft server in C++](../reference/library.md)
  or [reopen a Java replica](../java/restart.md). Python and Rust run
  Raft simulations with a virtual clock and in-memory disks.
- **A shared value.** [Run an ABD register](../abd/index.md) in any of
  the five languages. [Pass the same disks between them](../abd/index.md#can-rust-reopen-a-sign-last-used-by-c).
- **A Paxos service.** Call the [C rules](https://github.com/bringhurst/quorumkit/blob/master/api/c/include/quorumkit/paxos.h),
  drive [a C++ replica](../paxos/shop.md) or give each [Java client](../java/cashiers.md)
  a journal and transport.
- **A protocol experiment.** Try [Fast Paxos](../paxos/fast.md),
  [Ring Paxos](../paxos/ring.md) or [BPCon](../bpcon/index.md) in C,
  C++ or Java. Each example decides one slot.

The native library runs the [Lean rules](../raft/first-vote.md).
Read [what the proofs cover](../raft/raft-proof-guide.md) and
[how to test the host](../explanation/testing-architecture.md) before
putting a voter on your network.
