---
slug: /
sidebar_position: 1
---

# QuorumKit

You start a website where, for a dollar, anyone can rename the Moon.

At 9:00, someone names it **Steve**. At 9:01, your server dies. At 9:02,
a small, extremely vocal group of astronomers wants to know what to put
in the almanac.

How many computers do you need to remember the name if any one can die?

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

- [Elect yourself](./tutorials/first-replica.md) and name the Moon in C++.
- [Build and install](./how-to/build-and-test.md) the library.
- [Wire up the driver](./reference/library.md) or call the C ABI.
- [Lose a reply](./recipes/versioned-value.md) without selling the same name twice.
- [Find the shared voter](./explanation/raft-proof-guide.md) in the proof.
