# QuorumKit

QuorumKit is a distributed systems toolkit for building reliable systems, verifying existing implementations and experimenting with new algorithms.

- **[Build a replicated service](https://quorumkit.org/docs/api).** Start three Raft voters, submit a command and read the result on each voter.
- **[Check an existing system](https://quorumkit.org/docs/storage/shop).** Replay a recorded history offline. Find out whether a write survived a crash and which records you need to prove it.
- **[Try a new algorithm](https://quorumkit.org/docs/storage/stores).** Change how replicas are placed. Count the writers and copies on each host.

QuorumKit provides APIs for C, C++, Java, Python and Rust. Its [specifications and proofs](lean/README.md) are written in [Lean](https://lean-lang.org).

[Documentation](https://quorumkit.org/) · [Build and test](https://quorumkit.org/docs/how-to/build-and-test) · [Contributing](CONTRIBUTING.md)
