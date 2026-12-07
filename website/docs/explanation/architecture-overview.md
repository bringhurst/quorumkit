---
description: How the Lean core, C ABI, C++ library, and host fit together.
---

# Architecture

![Concentric circles showing the Lean core, the C ABI, the C++ library, and the host or adapter](./layers.svg)

Read the rings from the center out. Each layer wraps the one inside it.
Applications and adapters use the C++ driver. Language bindings can use
the C ABI.

The Lean library decides Raft transitions. It tracks terms, votes, leader
state, and voter lists. It checks log edits and commit advances.

The C ABI passes replica state and events to Lean. Bindings in other
languages can use this interface. The C++ `Replica` owns the C handle.
Create, use, and destroy a replica on the same thread.

The C++ driver owns elections, replication, voter changes, and commit and
apply positions. It calls storage before releasing replies and applies
committed entries in index order. A failed required write or apply stops
the replica until it reopens from disk.

The host implements storage and the application. It provides the clock,
checks peer identity, sends and receives messages, and transfers snapshot
data.

The proofs cover the Lean transitions under their stated assumptions.
Storage, transport, and application behavior need their own tests.
The [Raft papers and proof guide](./raft-proof-guide.md) gives a reading
order for the Lean modules and links to the rules they implement.
