---
slug: /
sidebar_label: Choose an adapter
---

# Which half of braft do you have?

Alice has the weekend to replace the north office voter at the National
Goose Registry. On Friday it runs stock braft. On Saturday the replacement
has to read its last vote from disk and answer the other offices. On
Monday the staff expect to open the same C++ program and carry on filing.

Which parts of braft does your program use? Read down to the last row
that applies.

| You have | CMake component | You get |
| --- | --- | --- |
| Packets or a disk | `Braft` | Codecs, storage, and a driver you tick yourself |
| A network | `BraftRpc` | `LiveRuntime` and `LiveReplica` on brpc |
| A program that calls `braft::Node` | `BraftNode` | A [shim](./shim.md) for a [subset of the C++ API](./coverage.md) |

Try the [packet driver on one laptop](./simulation.md). Then take a copy
of the stores. Recover the first entry from a snapshot and the second
from the log. Write a third with QuorumKit. If Alice puts the old binary
back on Monday, [can it read all three?](./handoff.md)

## Build

Install the [native tools](/docs/how-to/build-and-test), protobuf, and
`protoc`. From the checkout root:

```sh
cmake -S . -B build -DQUORUMKIT_BUILD_BRAFT_COMPAT=ON
cmake --build build
ctest --test-dir build --output-on-failure
```

That gives you the packet driver and the simulator. To put a real
voter on the network, add `-DQUORUMKIT_BUILD_BRPC=ON` to find brpc
through `pkg-config`, or have a parent project provide `brpc::brpc`.

## Install

With `QUORUMKIT_INSTALL` on, run
`cmake --install build --prefix /path/to/prefix`. Point the client's
`CMAKE_PREFIX_PATH` there and use the component from the table:

```cmake
find_package(QuorumKit CONFIG REQUIRED COMPONENTS Braft)
target_link_libraries(my_replica PRIVATE QuorumKit::Braft)
```

For a [live replica](./live.md), substitute `BraftRpc` in both places.
Use matching protobuf and brpc builds. The package checks for a loaded
`brpc::brpc` target before trying `pkg-config`.

### Link an existing braft application

[Build the shim](./shim.md) against your headers and schemas. Replace
libbraft on the link line, including in local admin tools.

## Run a replica

When you [start the worker and secure its listener](./live.md), the
other voters need to recognize the replacement as the same peer. That
matters in each of these cases:

- <span id="replica-identity-and-addresses">Two routes to one voter?</span> [Keep the peer ID](./routing.md).
- <span id="migrate-from-ipv4-to-ipv6">Changing address families?</span> [Roll out IPv6](./routing.md#migrate-from-ipv4-to-ipv6).
- <span id="administrative-rpcs">Adding a voter?</span> [Authorize CLI calls](./administration.md).

## Stock braft tests

With brpc enabled and stock braft installed, set
`QUORUMKIT_BUILD_BRAFT_INTEROP_TESTS=ON` and run
`ctest --test-dir build --output-on-failure -L interop`.
The first question in CI is whether the voters can talk. It adds a
stock voter after compaction, sends a snapshot, transfers leadership,
and checks writes on both engines. For rollback, check that each engine
can open the other's files.

## More information

[Check your build's features](./coverage.md), [try a rollback](./handoff.md),
or [make a snapshot transfer cheaper](./snapshots.md).
