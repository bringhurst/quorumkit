---
sidebar_label: Link the Node shim
---

# Keep the headers. Change the library.

If your program already calls `braft::Node`, try swapping one link
dependency. The number of copies of libbraft on the new link line should
be **zero**, including in your admin tools.

## Build against your braft release

Point CMake at the directory containing `braft/` and the source tree
containing `braft/raft.proto`.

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

Set `CMAKE_PREFIX_PATH` to the install prefix. Put the same braft headers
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

Set `raft_enable_leader_lease=false` on every peer. Keep replica IDs and
paths. Configure the [listener and callbacks](./node.md). Rehearse the
[round trip](./handoff.md) before touching a live voter.
