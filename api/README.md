# Pick a language

Ada buys a name for the Moon. Can the shop remember the sale after
its leader loses power? Start with [a Raft election](../website/docs/raft/index.md).
Follow the same vote through the C and C++ APIs, or run the whole shop
in Java.

| Language | Start here | Try it |
| --- | --- | --- |
| [C](c/include/quorumkit/) | [Raft transitions](c/include/quorumkit/raft.h) | [Crash the cashier](../tests/c/raft/simulation.c) |
| [C++](cpp/include/quorumkit/) | [Raft driver](cpp/include/quorumkit/raft/driver.hpp) | [Elect a leader](../website/docs/tutorials/first-replica.md) |
| [Java](java/) | [Raft simulation](java/src/main/java/org/quorumkit/raft/Simulation.java) | [Crash the leader](../website/docs/java/lost-leader.md) |
| [Python](python/) | [ABD register rules](python/src/quorumkit/abd.py) | [Read the sign](python/examples/sign.py) |
| [Rust](rust/) | [ABD register rules](rust/src/abd.rs) | [Read the sign](rust/examples/sign.rs) |

[Build the SDK](../website/docs/how-to/build-and-test.md) from the same
checkout as your application binding. Each language keeps its own examples.
Find the [Lean programs](../lean/examples/) beside the rules they run.
