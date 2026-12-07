# QuorumKit

QuorumKit is a Raft library with a Lean core, a C ABI, and a C++ API. The
braft adapter uses braft replica files and speaks its Raft and snapshot RPCs
over brpc.

## Build and test

Install [Elan](https://github.com/leanprover/elan), CMake 3.24 or newer, and
native C and C++20 compilers. Elan selects the version in `lean-toolchain`.

```sh
./test.sh
```

The script builds the Lean core, checks its axiom dependencies, and runs C
and C++ smoke tests. The audit allows `propext`, `Classical.choice`, and
`Quot.sound`.

Install protobuf with `protoc` to build the braft adapter and simulator:

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

Use `-DQUORUMKIT_BUILD_BRPC=ON` to find brpc through `pkg-config`. A parent
CMake project can provide the `brpc::brpc` target. Set
`QUORUMKIT_BUILD_BRAFT_COMPAT=OFF` to build only the core.

## Interfaces

- [`quorumkit.h`](cpp/include/quorumkit.h) is the C ABI.
- [`Replica`](cpp/include/quorumkit/replica.hpp) owns a replica handle in C++.
- [`Driver`](compat/braft/include/quorumkit/braft/driver.hpp) drives elections,
  replication, and ordered apply. The host passes time and delivers packets.
- [`LiveReplica`](compat/braft/include/quorumkit/braft/live_replica.hpp) runs
  the same driver on a worker. Replicas can share a brpc listener and workers.

Create, use, and destroy each `Replica` on one thread. A direct caller must
sync a new term, vote, or log edit before using it to acknowledge an RPC.
The braft driver handles those writes and stops on storage or apply errors.
It takes an expected term on each proposal. The host implements application
apply, snapshot, and network authorization callbacks.

## Membership and recovery

`ChangeVoters()` starts a change once the outstanding log has committed.
The leader catches up new peers, commits a joint configuration with both
quorums, and then commits the final configuration. A leader removed by that
change steps down. `CancelVoterCatchup()` can cancel before the joint record
is written. An elected leader can finish a joint change recovered from disk.

The driver writes a snapshot before it compacts the log. An incoming
snapshot must advance the commit index. A log suffix survives installation
only when it shares the snapshot's term at that index. Use one owner per
replica directory. Stop and join the old engine before opening its files
with the new engine.

## Documentation

- [First cluster](website/docs/tutorials/first-cluster.md) runs the standalone simulator.
- [Build and test](website/docs/how-to/build-and-test.md) lists test commands.
- [braft handoff](website/docs/how-to/migrate-from-braft.md) covers a storage handoff test.
- [Compatibility](website/docs/reference/compatibility.md) lists supported formats and limits.
- [Architecture](website/docs/explanation/architecture-overview.md) describes the core and host.

The proofs cover the Lean transitions under their stated assumptions. They
cover neither the storage and transport code nor a whole deployment. The
adapter has no braft C++ ABI or CLI service. See the compatibility reference
before testing a handoff.
