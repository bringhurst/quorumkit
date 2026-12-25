---
slug: /
sidebar_label: Start here
description: Run a replicated shop, simulate a crash and check what a receipt promises.
---

# QuorumKit

How soon can you send a receipt? Let's find out by running a shop on
several computers. QuorumKit lets us try a sale, crash a computer at the
worst possible moment and check what the others remember.

Here's the business plan. For a dollar, anyone can rename the Moon.

At 9:00, Ada pays her dollar. You send her a receipt that says **Steve**.
A minute later your server dies. Now a small, extremely vocal group of
astronomers wants to know what to put in the almanac.

You'd like to keep a second copy of the name. Easy enough. The trick
is deciding when it's safe to send Ada that receipt. Suppose you wait
until a majority of your computers have written down her order. How
many computers do you need to keep taking orders if any one can die?

| Computers | Votes for a majority | Votes left after one dies |
| ---: | ---: | ---: |
| 1 | 1 | 0 |
| 2 | 2 | 1 |
| 3 | 2 | 2 |

Three! Say A and B wrote down Steve and A died. B and C can still
agree on the next order. Better yet, B was there for the first one.
Every pair you pick has somebody in common with the pair that took
Ada's dollar.

Now suppose C takes the next order. How do we make sure it knows about
Steve? B has to do something with the information it has. That's where
we need a protocol.

In [Raft](./raft/index.md), B checks C's log before voting for C.
In [Paxos](./paxos/index.md), B tells C about Steve when C asks for
a promise. You can run both rules in Lean. What happens if C never
hears from B?

What if B tells Ada it voted for Steve and tells Bo it voted for
Shirley? Hire a fourth voter. [Run a BPCon drawing](./bpcon/index.md)
and find out why we need the voter who never voted.

## Where do you want to start?

- **Using C++?** [Install the library](./how-to/build-and-test.md), then
  [elect yourself](./tutorials/first-replica.md). You'll see why your first
  command gets index 2.
- **Using Java?** [Take Ada's order](./java/first-order.md),
  [crash the leader](./java/lost-leader.md) and
  [hand over the printer](./java/printer.md).
- **Build a service.** [Wire up the driver](./reference/library.md),
  [answer a read](./reference/reads.md), and [survive a lost reply](./recipes/versioned-value.md).
- **Break it.** [Unplug a voter](./explanation/testing-architecture.md) or
  [replay a partition](/compat/braft/simulation) without a network.
  [See how fast a follower catches up](./benchmarks.mdx).
- **Prove it.** [Give Bo a paintbrush](./abd/index.md) and find out why
  a read can finish a write. Then [pick a fight with Raft](./raft/raft-proof-guide.md).
  Each puzzle leads to the Lean code that settles it.
- **Compare protocols.** [What do we need to agree on?](./protocols/index.md)
  Try a Paxos ballot, ask SWIM where C went and pass a token around
  the print shop.
- **Already running braft?** [Choose an adapter](/compat/braft/) and
  [rehearse the trip back](/compat/braft/handoff).
