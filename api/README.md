# Pick a language

Ada buys a name for the Moon. Can the shop remember the sale after
its leader loses power? Start with [a Raft election](../website/docs/raft/index.md).
Pick a language below to follow the vote or run the whole shop.

| Language | Start here | Try it |
| --- | --- | --- |
| [C](c/include/quorumkit/) | [Raft transitions](c/include/quorumkit/raft.h) | [Crash the cashier](../tests/c/raft/simulation.c) |
| [C++](cpp/include/quorumkit/) | [Raft driver](cpp/include/quorumkit/raft/driver.hpp) | [Elect a leader](../website/docs/tutorials/first-replica.md) |
| [Java](java/) | [Raft simulation](java/src/main/java/org/quorumkit/raft/Simulation.java) | [Crash the leader](../website/docs/java/lost-leader.md) |
| [Python](python/) | [Raft simulation](python/src/quorumkit/raft.py) | [Count two sales](python/examples/till.py) |
| [Rust](rust/) | [Raft simulation](rust/src/raft.rs) | [Replay the sales](rust/examples/till.rs) |

[Build the SDK](../website/docs/how-to/build-and-test.md) from the same
checkout as your application binding. Each language keeps its own examples.
Find the [Lean programs](../lean/examples/) beside the rules they run.

## Can another host finish a write?

[Pass two ABD disks between all five languages](../website/docs/abd/index.md#can-rust-reopen-a-sign-last-used-by-c).
Each host reopens the same register and delivers a packet from the last
host. Follow the [C peer](c/include/quorumkit/abd/register.h) through
[C++](cpp/include/quorumkit/abd/register.hpp),
[Java](java/src/main/java/org/quorumkit/abd/Register.java),
[Python](python/src/quorumkit/abd/_register.py) and
[Rust](rust/src/abd/register.rs).
