---
slug: /
sidebar_label: Start here
---

# QuorumKit

You start a website where, for a dollar, anyone can rename the Moon.

At 9:00, someone names it **Steve**. At 9:01, your server dies. At 9:02,
a small, extremely vocal group of astronomers wants to know what to put
in the almanac.

How many computers do you need to keep taking orders if any one can die?

| Computers | Votes for a majority | Votes left after one dies |
| ---: | ---: | ---: |
| 1 | 1 | 0 |
| 2 | 2 | 1 |
| 3 | 2 | 2 |

Three! Any two can agree on an update. Any *other* two include somebody
who was there. Raft uses that overlap to keep a new leader from forgetting
a committed update.

QuorumKit puts those rules in Lean and runs them through a C++ driver.
You bring the disks, network, clock, and questionable business model.

## Where do you want to start?

- **Run it.** [Install the library](./how-to/build-and-test.md), then
  [elect yourself](./tutorials/first-replica.md). You'll see why your first
  command gets index 2.
- **Build a service.** [Wire up the driver](./reference/library.md),
  [answer a read](./reference/reads.md), and [survive a lost reply](./recipes/versioned-value.md).
- **Break it.** [Unplug a voter](./explanation/testing-architecture.md) or
  [replay a partition](/compat/braft/simulation) without a network.
  [See how fast a follower catches up](./benchmarks.mdx).
- **Prove it.** [Pick a fight with Raft](./explanation/raft-proof-guide.md).
  Each puzzle leads to the Lean code that settles it.
- **Already running braft?** [Choose an adapter](/compat/braft/) and
  [rehearse the trip back](/compat/braft/handoff).
