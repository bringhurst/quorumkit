# Architecture

The Lean library decides Raft transitions. It tracks terms, votes, leader
state, and voter lists. It checks log edits and commit advances.

The C ABI passes replica state and events to Lean. Bindings in other
languages can use this interface. The C++ `Replica` owns the C handle.
Create, use, and destroy a replica on the same thread.

The application owns log payloads, storage, time, and transport. It must
sync a new term, vote, or log edit before using it to acknowledge a request.
Apply committed entries in index order. Stop the replica after a write or
apply failure.

The proofs cover the Lean transitions under their stated assumptions.
Storage, transport, and application behavior need their own tests.
The [Raft papers and proof guide](./raft-proof-guide.md) gives a reading
order for the Lean modules and links to the rules they implement.
