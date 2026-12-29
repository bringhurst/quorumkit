---
sidebar_label: Link the Node shim
---

# Keep the headers. Change the library.

The north office can [reopen the band register](./handoff.md) with
QuorumKit. On Monday Alice needs to run the C++ application that calls
`braft::Node`. Which headers should she give the compiler? Which
library goes on the link line?

Keep the headers from your braft build. The shim implements a [subset
of the braft API](./coverage.md) against those declarations. Remove
**every** copy of libbraft from the link line, including in admin tools.

## Build against your braft release

Start at the QuorumKit checkout root with the [native build tools](./index.md#build)
and brpc. Replace the three paths below with your installed braft headers,
the matching source directory containing `braft/raft.proto` and a new
install directory for QuorumKit.

```sh
cmake -S . -B shim-build -DBUILD_TESTING=OFF \
  -DQUORUMKIT_INSTALL=ON \
  -DQUORUMKIT_BUILD_BRAFT_COMPAT=ON \
  -DQUORUMKIT_BUILD_BRPC=ON \
  -DQUORUMKIT_BUILD_BRAFT_CPP_SHIM=ON \
  -DQUORUMKIT_STOCK_BRAFT_INCLUDE=/path/to/braft/include \
  -DQUORUMKIT_BRAFT_PROTO_DIR=/path/to/braft/src
cmake --build shim-build
cmake --install shim-build --prefix /path/to/quorumkit
```

For [shared metadata](./storage.md), enable LevelDB support too. Keep
the installed schemas, license, and adjacent `NOTICE` if present. Set
`QUORUMKIT_BRAFT_LICENSE` when schemas live outside the braft checkout.

## Link the host

Now build your application against the shim you just installed. Set
`CMAKE_PREFIX_PATH` to the install prefix. Put the same braft headers
on the search path or set `QUORUMKIT_STOCK_BRAFT_INCLUDE` again.

```cmake
find_package(QuorumKit CONFIG REQUIRED COMPONENTS BraftNode)
target_link_libraries(my_replica PRIVATE QuorumKit::BraftNode)
```

CMake checks `raft.h`, `cli.h`, `configuration.h`, `storage.h`, and enabled
feature headers such as `snapshot_throttle.h`. Match the rest too, including
brpc, gflags, protobuf library, and `protoc`. Available calls depend on
the headers and schemas. [Check the subset](./coverage.md).

## Before the first election

Getting the program to link settles which calls are available. To check
when the callbacks run, use the [round trip](./handoff.md) before
touching a live voter. Keep replica IDs and paths and set
`raft_enable_leader_lease=false` on every peer. Start with the callback
that tells the client [its write succeeded](./node.md).
