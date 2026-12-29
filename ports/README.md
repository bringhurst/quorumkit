# Install QuorumKit with vcpkg

Bob needs to build the south office voter on a machine with no SDK.
How will `find_package(QuorumKit)` find the driver?

Give vcpkg this directory as an **overlay**. It finds the `quorumkit`
recipe here, downloads the source and checks its SHA-512 digest before
building.

## In your application

Start with a bootstrapped [vcpkg](https://learn.microsoft.com/vcpkg/get_started/get-started)
checkout, [Elan](https://github.com/leanprover/elan) on `PATH`, CMake 3.24+
and C and C++20 compilers. Use a native x64 or arm64 triplet on Linux or
macOS. Lake builds for the machine running Lean.

Add `quorumkit` to your `vcpkg.json`. Here's a complete manifest:

```json
{
  "builtin-baseline": "9eec002df1cd109f8f104cd966a763daf9751489",
  "dependencies": ["quorumkit"]
}
```

In `CMakeLists.txt`, after creating your executable:

```cmake
find_package(QuorumKit CONFIG REQUIRED)
target_link_libraries(my_replica PRIVATE QuorumKit::Raft)
```

Set `VCPKG_ROOT` to your vcpkg checkout and `QUORUMKIT` to this repository.
From your application's root:

```sh
cmake -S . -B build \
  -DCMAKE_TOOLCHAIN_FILE="$VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake" \
  -DVCPKG_OVERLAY_PORTS="$QUORUMKIT/ports"
cmake --build build
```

Once the application links, try running it on a machine without your
vcpkg tree. There's a small surprise here. The driver is a static
archive, so it went into the executable. The C ABI and Lean runtime
are shared libraries, even on `x64-linux` and `arm64-osx`. Ship both
shared libraries together and keep the notices in
`share/quorumkit/copyright`. Your users can leave Elan at home.

## Choose a feature

The default package includes the C and C++ APIs for ABD, Paxos and Raft.
Run [the Paxos takeover](../api/cpp/examples/paxos/takeover.cpp) with an in-memory
journal. Give each [durable voter](../website/docs/paxos/power.md) its
own directory.

To crash a leader and replay [two corrections](../tests/c/raft/simulation.c), link the
[Raft simulator](../api/c/include/quorumkit/raft/simulation.h) with
`QuorumKit::RaftSimulation`. To read the sign after a writer loses its
receipt, link the [ABD simulator](../api/c/include/quorumkit/abd/simulation.h)
with `QuorumKit::AbdSimulation`. Ship each simulator's shared library
with the client that uses it.

See [the target list](quorumkit/usage) for Fast and Ring Paxos and the
individual Raft transitions. To run a [live Raft voter](../api/c/include/quorumkit/raft/peer.h)
or use the [braft packet driver](../compat/braft/docs/index.md), replace
`"quorumkit"` in the dependency list with:

```json
{ "name": "quorumkit", "features": ["braft"] }
```

For a live voter, include `quorumkit/raft/peer.h` and link the shared
library. Give each voter its own directory and connect your transport.
For the [three-process example](../website/docs/api/c.md#three-voters-in-separate-processes),
build the SDK from source with braft and TLS enabled.

```cmake
find_package(QuorumKit CONFIG REQUIRED)
target_link_libraries(my_replica PRIVATE QuorumKit::RaftPeer)
```

For the braft adapter, choose `merged-meta` if several groups share
term and vote records in LevelDB. This also enables `braft`. Both
features bring in protobuf and expose the same adapter target:

```cmake
find_package(QuorumKit CONFIG REQUIRED COMPONENTS Braft)
target_link_libraries(my_replica PRIVATE QuorumKit::Braft)
```

For the live brpc server, Node shim, or edits in your working tree,
[build from source](../website/docs/how-to/build-and-test.md).
The overlay always builds the revision in [portfile.cmake](quorumkit/portfile.cmake).
