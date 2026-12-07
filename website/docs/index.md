---
slug: /
sidebar_position: 1
---

# QuorumKit

QuorumKit is a Raft library with consensus rules checked in Lean. Use the
C++ driver to run a replica with your storage and transport. Language
bindings can use the C ABI to call the Lean transitions.

- [Tutorials](./tutorials/first-replica.md) start with a single-voter election.
- [How-to guides](./how-to/build-and-test.md) cover builds and testing.
- [Reference](./reference/library.md) describes the public interfaces.
- [Explanation](./explanation/architecture-overview.md) describes the core and host.
- [Recipes](./recipes/versioned-value.md) cover retry-safe updates and worker fencing.
