# Build and test

Before we write a line of C++ for the Moon shop, let's run an election
we know works. QuorumKit's tests use the same driver we'll use to take
Ada's order.

Install [Elan](https://github.com/leanprover/elan), CMake 3.24+, and
C and C++20 compilers. Elan reads the Lean version from `lean-toolchain`.
From the repository root, build the library and run its tests:

```sh
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build
ctest --test-dir build --output-on-failure
```

If you watch the `ctest` output, you'll see a test called
`quorumkit-native`. It runs `./test.sh`, so you can also run that
script directly. Along with the native smoke tests it rechecks the
Lean proofs and asks what they took on faith. The entire guest list
is `propext`, `Classical.choice`, and `Quot.sound`.

## Install the library

The tests know where to look for a freshly built driver. Our shop will
find it the way any other application would, in an installed copy of
the SDK. On Linux or macOS, run:

```sh
cmake --install build --prefix "$HOME/.local/quorumkit"
```

Keep that path handy. We'll pass it to CMake as `CMAKE_PREFIX_PATH`.
Then any application with a target called `my_app` can pick up the
headers and libraries with two lines:

```cmake
find_package(QuorumKit CONFIG REQUIRED)
target_link_libraries(my_app PRIVATE QuorumKit::Raft)
```

You can now [submit an order in C](../api/c.md) or
[run a Raft election in C++](../tutorials/first-replica.md).
To crash a leader from C, link `QuorumKit::RaftSimulation` and include
`<quorumkit/raft/simulation.h>`. Follow [two sales](https://github.com/bringhurst/quorumkit/blob/master/tests/c/raft/simulation.c)
through `Crash`. The virtual clock runs the same Raft drivers. Each voter
has an in-memory disk that lasts until the group closes. `LateSale` gives
the first order one millisecond. Does it show up on the next read?
Try [the same sale in Python](../raft/python-replay.md) with an installed wheel.

[Link a Rust application](../raft/rust.md) to the SDK and
[replay both sales](../raft/rust-replay.md).

To host a voter in C or C++, install `protoc` and the protobuf development
library. Configure with `-DQUORUMKIT_BUILD_BRAFT_COMPAT=ON` and install
the SDK again. Link `QuorumKit::RaftPeer`. Include
[`<quorumkit/raft/peer.hpp>`](https://github.com/bringhurst/quorumkit/blob/master/api/cpp/include/quorumkit/raft/peer.hpp)
in C++ or [`<quorumkit/raft/peer.h>`](https://github.com/bringhurst/quorumkit/blob/master/api/c/include/quorumkit/raft/peer.h)
in C.
Follow [A's request to B](https://github.com/bringhurst/quorumkit/blob/master/tests/c/raft/peer.c)
in `Three`. Each voter owns a directory. The host drives the clock,
authenticates senders and applies each command before sending replies.
Keep each call ticket until its reply or timeout. Reopening A gives it
a fresh set of tickets.

To [lose Ada's write receipt](../abd/c.md#can-bo-finish-an-interrupted-write-in-c),
link `QuorumKit::AbdSimulation` and include `<quorumkit/abd/simulation.h>`.

To [try a Paxos ballot](../paxos/shop.md), link `QuorumKit::Paxos`.
To [pass a vote around a ring](../paxos/ring.md#restart-b-in-c), link
`QuorumKit::RingPaxos`.
The rest of this page is for the day you're changing the library itself.

## Check a Java change

With the [Java build tools](../java/first-order.md#open-for-business), run
`cd api/java`, `./gradlew build` and `./test-guide.sh`. The build checks
Javadoc, runs Error Prone, the Checker Framework, SpotBugs and Spotless,
then runs tests against the standalone JAR. The guide runs the programs
on the site and checks their output. Use `./gradlew spotlessApply` to
format Java sources, Javadoc examples and guide programs. Import each
class or static member by name. Keep dependency versions in the
[catalog](https://github.com/bringhurst/quorumkit/blob/master/api/java/gradle/libs.versions.toml).

## Run with sanitizers

Each CMake build directory has its own Lean artifacts. That lets you keep
a working build around while you try a different compiler or investigate
a crash. Even two checkouts built by the same host project get separate
Lean workspaces.

For memory errors and undefined behavior, install Clang and the protobuf
compiler and development libraries. Run:

```sh
./test-sanitizers.sh
```

This runs the native tests and adapter simulations with ASan and UBSan.
Choose compilers with `CC` and `CXX`. When you change flags, pass a fresh
build directory as the first argument. Lake and installed dependencies
build separately. The script lets Lean manage its alternate signal stack
and suppresses LeakSanitizer reports from Lean's GMP allocator.

For a suspected race, use a Clang with TSan. On Linux, build the pinned
Lean release with `-DUSE_MIMALLOC=OFF` as CI does. TSan can then see
memory reuse through the system allocator. Run the native C and C++ code
in a separate build:

```sh
./test-thread-sanitizer.sh
```

## Package an installed SDK

CI runs on Ubuntu. On macOS, run `./test.sh` locally, then
[move the SDK and test it](./package.md) from a fresh directory. Keep
the Lean runtime beside the native library. The licenses travel with
the SDK too. Your users can leave Elan and Lake at home.

If your application takes over the driver's work, link `QuorumKit::RaftCore`
for the Raft C++ transition wrapper. The C targets are `QuorumKit::RaftC`,
`QuorumKit::AbdC`, `QuorumKit::PaxosC`, `QuorumKit::FastPaxosC` and
`QuorumKit::RingPaxosC`.
Check the C exports in `api/c/abi.txt`. QuorumKit is unreleased. Build the
library, headers and callers from the same revision. Use a fresh group
when the format changes. A missing or unreadable disk stops an existing
voter. For stock braft interoperability, see the [adapter build](/compat/braft/).

## Check a signed decision

To include [the BPCon voters and verifier](../bpcon/receipt.md),
install the OpenSSL development package (version 3.5 or later) and pass
`-DQUORUMKIT_BUILD_BPCON=ON` when configuring the SDK. Link
`QuorumKit::BPConC` for C or `QuorumKit::BPCon` for C++.
Ship the matching `libcrypto` runtime if you link
it dynamically. The extra exports are in `api/c/bpcon-abi.txt`.

Set `QUORUMKIT_BUILD_BPCON=ON` in the environment when running `./test.sh`
or either sanitizer script directly. Pass `-DTEST_BPCON=ON` to the
[installed consumer build](./package.md) to require this component.

## Observe a replica

Once the shop can elect a leader, how do you tell when it changes?
The [observability example](https://github.com/bringhurst/quorumkit/tree/master/api/cpp/examples/observability)
samples `ReplicaView` on either side of an election and passes the
samples to a reporting thread. Only the example needs spdlog and
OpenTelemetry. [Time an order in Java](../java/telemetry.md) to compare
the two shops. To time a change, [check the benchmark history](../benchmarks.mdx)
and measure both revisions on your own machine.
