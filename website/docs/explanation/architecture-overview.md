# Architecture

The Lean library decides Raft transitions. It tracks terms, votes, leader
state, and active voter lists. It checks log edits and commit advances.
The proof audit runs with the native smoke tests. The proofs have assumptions
about the inputs. They cover the Lean rules and do not establish the safety of
the C++ storage or networking code.

The C ABI passes replica state and events to Lean. The C++ `Replica` owns the
C handle. Create, use, and destroy a replica on the same thread. A binding in
another language can call the C ABI without using C++ types, protobuf, or
brpc.

The C++ driver schedules elections and replication, writes braft files, and
applies committed entries in order. The same driver runs on the live brpc
worker and under the [deterministic simulator](testing-architecture.md).
Application payloads stay in the host. A failure writing state or applying a
committed entry stops the replica.

The braft adapter owns the disk and wire encodings. Keep those encodings out
of the C ABI and the Lean transitions. A different transport can drive the
C++ driver by forwarding packets, time, and results. Support for a different
disk or wire format needs a driver boundary that carries typed messages and
log records.

The live worker holds the directory lock while recovering Raft state,
preparing application state, and loading a snapshot. It registers the RPC
route after those steps. Snapshot downloads run on separate workers. The
replica checks the term and position again before installing the result.
