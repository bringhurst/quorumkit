---
slug: /
sidebar_label: Start here
---

# QuorumKit

You start a website where, for a dollar, anyone can rename the Moon.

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

Raft uses that overlap when the computers elect a leader to take the
next order. The election rules give B a way to stop C from taking over
with a log that forgot Steve. QuorumKit implements those rules in Lean.
Its C++ driver calls them as your program delivers messages and ticks
the clock.

Let's see what the driver does with **one** computer first. That gives
us an election we can win without writing any networking code.

## Where do you want to start?

- **Run it.** [Install the library](./how-to/build-and-test.md), then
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
- **Prove it.** [Pick a fight with Raft](./explanation/raft-proof-guide.md).
  Each puzzle leads to the Lean code that settles it.
- **Compare protocols.** [What do we need to agree on?](./protocols/index.md)
  Try a Paxos ballot, ask SWIM where C went and pass a token around
  the print shop.
- **Already running braft?** [Choose an adapter](/compat/braft/) and
  [rehearse the trip back](/compat/braft/handoff).
