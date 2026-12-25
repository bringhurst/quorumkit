---
slug: /explanation/architecture-overview
sidebar_label: Follow a vote through the code
description: Follow a vote from a network packet to a disk write and back.
---

# Who gets to say yes?

With three voters, A needs one neighbor to agree that it should take
Ada's order. Imagine we've wired up the network and A has already asked
around to see whether an election is worth starting. Now it sends B a
real vote request: “It's A. Can I have your vote in term 8?”

A *term* is an election number. B can vote for one candidate in term 8.
It gets a fresh choice in term 9. That makes the number just as important
as the name on the ballot.

B has to answer four questions before it can send back a yes. Here's
where each question lands as the packet travels through QuorumKit.

![The host wraps the C++ library, which wraps the C ABI and Lean core](./layers.svg)

1. **Is it A?** B's host authenticates the sender and checks that it's
   allowed to speak for A. The host owns the transport, so it can do
   that before it hands the request to the driver.
2. **What have we already promised?** The C++ driver recovered the term,
   vote, and log when it opened. [Driver::ReceiveVote][driver] passes the
   request to [ReplicaState::Vote][state]. The C++ [Replica][wrapper]
   owns the C handle for that state. If you're [writing a binding](../reference/transitions.md),
   keep the handle on one thread from creation through destruction.
3. **Can A have the vote?** The C ABI carries the question into Lean.
   [The core][vote] checks the term, B's prior vote, and how A's log
   compares with B's. Suppose the answer is yes.
4. **Can we tell A yet?** The driver asks the host to make the new term
   and vote durable first. If the write fails, the driver stops. The host
   has to reopen it from disk.

Try leaving out that last question. B votes for A, sends the reply,
crashes, and forgets A. Along comes C, also campaigning in term 8. B
sees no reason to refuse. Now A and C each have two votes. Which one
gets to name the Moon?

That's why the host has a job at **both** ends of the trip. It checks
who's asking on the way in and makes the promise stick on the way out.
The host also provides the clock, moves snapshots, and applies orders.
We've followed a vote through B. Now let's [get the answer back to A](../reference/library.md).

[driver]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/src/raft/driver_election.cpp
[state]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/src/raft/replica_state.cpp
[wrapper]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/core/include/quorumkit/raft/replica.hpp
[vote]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/Vote.lean
