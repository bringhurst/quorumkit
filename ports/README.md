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
`QuorumKit::RaftSimulation`. To read the sign after the writer loses the
reply, link the [ABD simulator](../api/c/include/quorumkit/abd/simulation.h)
with `QuorumKit::AbdSimulation`. Ship each simulator's shared library
with the client that uses it.

A Raft call can pause with `QUORUMKIT_RAFT_SIM_NEEDS_APPLY`. Use
`quorumkit_raft_sim_pending` to read one command or snapshot event.
Finish that callback before passing its ticket to `quorumkit_raft_sim_finish`.
Repeat while the call needs application work. The original deadline still
applies. Close the group if a callback fails.

Use the same targets from C++20. [Restart a Raft voter](../tests/cpp/raft/simulation.cpp)
with `quorumkit/raft/simulation.hpp`. [Finish Alice's write](../tests/cpp/abd/simulation.cpp)
with `quorumkit/abd/simulation.hpp` after the front desk loses power.

To run [two groups on one clock](../tests/c/raft/timeline.c), link
`QuorumKit::RaftSimulation` and include `quorumkit/raft/timeline.h`.
The Registry can cut the south office off from the fee book and still
send print jobs there. Save each packet under its ticket. When the
clock returns that ticket, check whether the link dropped the packet
before delivering it to the current voter. Release the packet either way.

See [the target list](quorumkit/usage) for Fast and Ring Paxos and the
individual Raft transitions. To run a [live Raft voter](../api/c/include/quorumkit/raft/peer.h)
or use the [braft packet driver](../compat/braft/docs/index.md), replace
`"quorumkit"` in the dependency list with:

```json
{ "name": "quorumkit", "features": ["braft"] }
```

For a live voter, include `quorumkit/raft/peer.h` and link the shared
library. Give each voter its own directory and connect your transport.
Call `quorumkit_raft_peer_open` with the same [snapshot format](../website/docs/raft/processes.md#can-b-use-as-image)
on every voter. The peer uses zlib to check the complete image. Rebuild
all clients with the matching header before switching the group.
Prepare the private state before confirming the image ticket. Activate
it on `RESTORE`. When you drive your own transport, take the reply
with `quorumkit_raft_peer_take_reply` after the last update.

Check the encoded state against `QUORUMKIT_RAFT_MAX_SNAPSHOT_BYTES`.
The native peer offers one image at a time. C++ driver hosts can set
`DriverOptions::max_snapshot_flights` to share a fixed number of slots
across lagging followers. Rebuild the driver and caller together.

To [read through a committed position](../website/docs/reference/reads.md#has-the-south-office-applied-alices-correction),
pass the group, term and index to `quorumkit_raft_peer_check_applied`.
Keep driving the voter while the call returns `PENDING`.

For a [queued write](../website/docs/raft/processes.md#did-alice-pay-twice),
pass one deadline to `quorumkit_raft_peer_queue_write`. A caller can stop
waiting from another thread. Keep applying commands after cancellation.
Look up the saved result by request ID if the outcome is unknown.

For a [fresh read](../website/docs/reference/reads.md#check-a-read-in-the-owner-loop),
start a quorum round and drive the voter until it can answer. After a
[leadership transfer](../website/docs/raft/processes.md#who-won-the-election),
check the new leader's name and term before stopping the old voter.
To [retire a removed voter](../website/docs/raft/processes.md#can-b-restart-after-removal),
close it and pass a fresh membership read to `quorumkit_raft_peer_retire`.
Exclude other voter changes until the call finishes.

For the [three-process example](../website/docs/api/c.md#three-voters-in-separate-processes),
build the SDK from source with braft and TLS enabled.

```cmake
find_package(QuorumKit CONFIG REQUIRED)
target_link_libraries(my_replica PRIVATE QuorumKit::RaftPeer)
```

To copy a published Raft snapshot to a [private queue](../website/docs/raft/backup.md),
choose `backup`. This builds the native voter with OpenSSL 3.5 or later.
The braft adapter is optional.

```json
{ "name": "quorumkit", "features": ["backup"] }
```

```cmake
find_package(QuorumKit CONFIG REQUIRED COMPONENTS RaftPeer)
target_link_libraries(my_replica PRIVATE QuorumKit::RaftPeer)
```

Include `quorumkit/raft/backup.hpp`. Reserve space on a worker, call
`Pin` on the voter and hand the job back to the worker for `Finish`.
The resulting copy stays on the local volume. Keep it until the remote
worker has verified the archive and saved its receipt.

Run `tools/quorumkit/quorumkit-archive --help` under the installed triplet.
CMake names the worker `QuorumKit::Archive`. Follow the [recovery
drill](../website/docs/raft/recover-book.md) to check both saved replies
with `quorumkit/raft/seed.hpp` after removing the queue.

For the braft adapter, choose `merged-meta` if several groups share
term and vote records in LevelDB. This also enables `braft`. Both
features bring in protobuf and expose the same adapter target:

```cmake
find_package(QuorumKit CONFIG REQUIRED COMPONENTS Braft)
target_link_libraries(my_replica PRIVATE QuorumKit::Braft)
```

## Which address can the Registry give voter 7?

Choose `brpc` for a live server and the RPC client. This enables `braft`.

```cmake
find_package(QuorumKit CONFIG REQUIRED COMPONENTS BraftRpc)
target_link_libraries(my_replica PRIVATE QuorumKit::BraftRpc)
```

Choose `braft-node` to compile existing `braft::Node` calls. This enables
`brpc` and adds the [Node shim](../compat/braft/docs/node.md). The port
builds the shim and its protobuf files from the same stock revision.
`QuorumKit::BraftNode` puts those headers on your include path. Leave
`libbraft` off the link line. The shim implements `Node`.

```json
{ "name": "quorumkit", "features": ["braft-node"] }
```

```cmake
find_package(QuorumKit CONFIG REQUIRED COMPONENTS BraftNode)
target_link_libraries(my_replica PRIVATE QuorumKit::BraftNode)
```

Try [the office server](../tests/vcpkg/office.cpp). The operating system
picks a free loopback port. The program checks that the voter ID includes
that address and the local index 7. It refuses every RPC and exits before
starting an election.

Use the setup above and Ninja. For the brpc dependency tree use CMake
4.4.3. CMake 4.5.2 rejects a header path in Boost.Locale 1.92. Copy the
[project](../tests/vcpkg/CMakeLists.txt) and [manifest](../tests/vcpkg/vcpkg.json)
into a fresh directory. The `node` feature in this manifest requests
`braft-node` and `merged-meta`.

```sh
work=$(mktemp -d)
cp "$QUORUMKIT/tests/vcpkg/"{CMakeLists.txt,office.cpp,vcpkg.json} "$work/"
cmake -S "$work" -B "$work/build" -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE="$VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake" \
  -DVCPKG_OVERLAY_PORTS="$QUORUMKIT/ports" \
  -DVCPKG_MANIFEST_FEATURES=node
cmake --build "$work/build"
"$work/build/office"
rm -rf "$work"
```

Expect `fees: voter 7`. The overlay builds the revision in
[portfile.cmake](quorumkit/portfile.cmake). To try local edits,
[build from source](../website/docs/how-to/build-and-test.md).
