# QuorumKit

QuorumKit is an experimental library for building and verifying distributed
systems. It has two main features you can use independently:

- **Use the algorithms directly.** Call QuorumKit's [APIs](api/) from your
  application. For example, Raft and Paxos help computers agree on the order
  of updates. Lean, a proof assistant, checks the mathematical proofs that
  come with the algorithms. These APIs work without Witness.

- **Check an existing system.** Use [Witness](witness/) to record events
  during a C++ test and find the first step that broke a rule. For example,
  you can check whether a server ever exceeded its connection limit.
  Witness works with your own algorithms.

[Read the QuorumKit documentation](https://quorumkit.org/docs/) for build
instructions, guides to the proofs and examples in C, C++, Java, Python
and Rust.
