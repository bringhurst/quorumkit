---
slug: /explanation/architecture-overview
sidebar_label: Follow a vote through the code
description: Follow a vote from a network packet to a disk write and back.
---

# Who gets to say yes?

The north office would like to handle the correction to file 1042. Its
computer, A, has already asked around to see whether an election is
worth starting. Now a request arrives at the front desk, B:

> It's A. Can I have your vote in term 8?

With three voters, a yes from the front desk would settle the election.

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

Try sending the reply first. The north office gets its second vote and
the lights go out at the front desk before the disk write. When power
returns, the ferry office (C) is on the line. It too wants a vote in
term 8. The page for that term is blank.

You now have two leaders, each with a majority, both ready to correct
file 1042. [Put the power cut on either side of the save](./elections.md#give-b-an-alibi).
Which way round keeps the front desk from signing twice?

The host checks who's asking on the way in and makes the promise stick
on the way out. It also reads the clock, moves snapshots and applies
commands. [Follow the reply back to the north office](../reference/library.md).

[driver]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/src/raft/driver_election.cpp
[state]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/src/raft/replica_state.cpp
[wrapper]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/core/include/quorumkit/raft/replica.hpp
[vote]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/Vote.lean
