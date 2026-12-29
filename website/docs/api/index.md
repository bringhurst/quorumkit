---
slug: /api
sidebar_label: Language APIs
description: Run your first QuorumKit program in C, C++, Java, Python or Rust. Each guide includes the code, build commands and expected output.
---

# Language APIs

File 1042 at the National Goose Registry has two boxes:

| Goose | Inspector |
| --- | --- |
| Dave | Steve |

Dave did the inspection. He'd like you to start with the first box.

Give each voter just that box. It starts with the four bytes of `Dave`.
Alice's command is the five bytes of `Steve` (`53 74 65 76 65` in hex).
The file number and the inspector's box stay on the form.

Start with one Raft voter to see where the old name goes. Then run
three voters in separate processes. Only the leader proposes the
correction. When can each voter print *Steve*?

Choose a language for setup, code and expected output:

[**C**](./c.md) · [**C++**](../tutorials/first-replica.md) · [**Java**](../java/correction.md) · [**Python**](../raft/python.md) · [**Rust**](../raft/rust.md)

Start from [a QuorumKit checkout](https://github.com/bringhurst/quorumkit).
Build the language package and native libraries from the same revision.
The examples run on Linux and macOS.

## What can I build next?

If the leader dies after replying, can a voter that still shows Dave
[win the election](../raft/index.md)? Follow the vote or [choose a
protocol](../guides.md) for the guarantee you need.

All five languages can host a Raft voter, [add and remove live voters](../raft/processes.md#give-b-a-vote),
run a Raft simulation and drive an ABD register. Raft derives each
majority from its voter list. ABD, Paxos and BPCon use fixed groups.
C, C++ and Java also cover Paxos and BPCon.
Run a SWIM detector on your own event loop in [C](../swim/c.md),
[C++](../swim/cpp.md), [Java](../java/probe.md), [Python](../swim/python.md)
or [Rust](../swim/rust.md).
[Pass the same register
between all five languages](../abd/index.md#can-rust-reopen-a-sign-last-used-by-c).

Ready to connect the pieces? [Issue a certified copy](../recipes/combining-protocols.md)
or [test a crash](../explanation/testing-architecture.md).
