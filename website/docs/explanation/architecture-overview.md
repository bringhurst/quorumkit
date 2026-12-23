---
sidebar_label: Follow a vote through the code
description: Follow a vote from a network packet to a disk write and back.
---

# Who gets to say yes?

A packet arrives. “Hi! It's Bob. Can I have your vote in term 8?”

Count the questions hiding in that packet.

![The host wraps the C++ library, which wraps the C ABI and Lean core](./layers.svg)

1. **Is it Bob?** The host authenticates the sender and checks that Bob
   may speak for this peer. It owns transport, storage, time, snapshot
   transfers, and the application.
2. **What have we already promised?** The C++ driver recovered the term,
   vote, and log when it opened. [Driver::ReceiveVote][driver] passes the
   request to [ReplicaState::Vote][state]. The C++ [Replica][wrapper]
   owns a C handle. Create, use, and destroy it on the same thread.
3. **Can Bob have the vote?** The C ABI carries the question into Lean.
   [The core][vote] checks the term, prior vote, and log. Language
   bindings can [ask it directly](../reference/transitions.md).
4. **Can we tell Bob yet?** The driver makes the new term and vote
   durable first. If the write fails, it stops. Reopen from disk.

Now try removing question 4. Vote for Bob, send the reply, crash, forget
Bob. Alice asks for your vote in term 8. Oops.

That last question is why the [proofs](./raft-proof-guide.md) and
[crash tests](./testing-architecture.md) both matter. A theorem about
durable votes can't flush your disk for you.

[driver]: https://github.com/bringhurst/quorumkit/blob/master/cpp/src/driver.cpp
[state]: https://github.com/bringhurst/quorumkit/blob/master/cpp/src/replica_state.cpp
[wrapper]: https://github.com/bringhurst/quorumkit/blob/master/cpp/core/include/quorumkit/replica.hpp
[vote]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Vote.lean
