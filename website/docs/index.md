---
slug: /
sidebar_position: 1
---

# QuorumKit

QuorumKit runs Raft rules in Lean behind a C ABI and a C++ interface. The
braft adapter reads braft replica directories and exchanges Raft messages
with braft. Northguard uses braft in the broker and exercises QuorumKit in
its test suite.

- [Tutorials](./tutorials/first-cluster.md) start with a simulated cluster.
- [How-to guides](./how-to/build-and-test.md) cover builds and testing.
- [Reference](./reference/compatibility.md) lists the braft compatibility surface.
- [Explanation](./explanation/architecture-overview.md) describes the core, driver, and host.
