---
slug: /
sidebar_label: Choose an adapter
---

# Which half of braft do you have?

A directory full of numbered files? A running server that speaks brpc?
A million lines of C++ containing the word `braft`?

You can bring any of the three. Start at the lowest row you need.

| You have | CMake component | You get |
| --- | --- | --- |
| Packets or a disk | `Braft` | Codecs, storage, and a driver you tick yourself |
| A network | `BraftRpc` | `LiveRuntime` and `LiveReplica` on brpc |
| A program that calls `braft::Node` | `BraftNode` | A [shim](./shim.md) for a [subset of the C++ API](./coverage.md) |

Replacing a running voter? [Take a copy first](./handoff.md). If you'd
rather watch a leader crash in captivity, [run the simulator](./simulation.md).

## Build

Install the [native tools](/docs/how-to/build-and-test), protobuf, and
`protoc`. From the checkout root:

```sh
cmake -S . -B build -DQUORUMKIT_BUILD_BRAFT_COMPAT=ON
cmake --build build
ctest --test-dir build --output-on-failure
```

For RPCs add `-DQUORUMKIT_BUILD_BRPC=ON` to find brpc through `pkg-config`,
or have a parent CMake project provide `brpc::brpc`.

## Install

With `QUORUMKIT_INSTALL` on, run
`cmake --install build --prefix /path/to/prefix`. In the client:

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

[Start the worker and secure its listener](./live.md). Then try these:

- <span id="replica-identity-and-addresses">Two routes to one voter?</span> [Keep the peer ID](./routing.md).
- <span id="migrate-from-ipv4-to-ipv6">Changing address families?</span> [Roll out IPv6](./routing.md#migrate-from-ipv4-to-ipv6).
- <span id="administrative-rpcs">Adding a voter?</span> [Authorize CLI calls](./administration.md).

## Stock braft tests

With brpc enabled and stock braft installed, set
`QUORUMKIT_BUILD_BRAFT_INTEROP_TESTS=ON` and run
`ctest --test-dir build --output-on-failure -L interop`.
CI adds a stock voter after compaction, sends a snapshot, transfers
leadership, and checks writes on both engines. Then it tries something
scarier: letting each engine open the other's files.

## More information

[Check your build's features](./coverage.md), [try a rollback](./handoff.md),
or [make a snapshot transfer cheaper](./snapshots.md).
