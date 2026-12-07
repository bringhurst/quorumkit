---
sidebar_position: 2
---

# Fence a worker after reassignment

Use this recipe when a worker can pause, lose contact, and later resume
with an old assignment. Apache Curator's
[Shared Reentrant Lock](https://curator.apache.org/docs/recipes-shared-reentrant-lock/)
describes the uncertainty that follows a lost connection. Here the
resource receiving the work checks a fencing token on each write.

1. Store the worker ID in a [versioned value](./versioned-value.md) for
   each resource. Assign or reassign the worker with a conditional change.
2. Use the successful change's revision as the new worker's token. The
   resource installs the token only if it is at least the highest token
   the resource has saved. Start work after the resource confirms it.
3. Include the token with every write. The resource checks that the token
   equals the current fence and writes the data in one transaction.
4. To clear an assignment, change it only at the expected revision. Install
   the new fence to stop writes from the former worker even when there is
   no replacement yet.

The resource must persist the fence across restart. Keep a separate fence
per resource. Authorize changes and token installation so that any worker
cannot install an arbitrary number. A fencing token is a sequence number.
It does not identify or authenticate the holder by itself.

An old worker can still write until the next fence reaches the resource.
The committed assignment alone cannot stop an external write. Do not use
this recipe for a resource that cannot check the token and write atomically.

The [C++ example](https://github.com/bringhurst/quorumkit/blob/master/examples/recipes/revision.hpp)
shows the check on a single-threaded resource. In `revision_simulation`, a
new leader accepts a reassignment and the resource rejects a delayed write
from the old worker. The [Lean model](https://github.com/bringhurst/quorumkit/blob/master/examples/recipes/Revision.lean)
proves that installing a fence never lowers it and that a prior token fails
the check after a higher token is installed.
