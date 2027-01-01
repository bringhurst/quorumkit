# Build and test

Can the front desk vote twice if it loses power? Run the tests before
you write a line of C++. They use the same Raft driver that will handle
Alice's correction to file 1042.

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

Install the SDK so your application can find the driver. On Linux or
macOS, run:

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

You can now [correct a file in C](../api/c.md) or
[run a Raft election in C++](../tutorials/first-replica.md).
To crash a leader from C, link `QuorumKit::RaftSimulation` and include
`<quorumkit/raft/simulation.h>`. Follow [two edits](https://github.com/bringhurst/quorumkit/blob/master/tests/c/raft/simulation.c)
through `Crash`. The virtual clock runs the same Raft drivers. Each voter
has an in-memory disk that lasts until the group closes. `LateEdit` gives
the leader one millisecond. Does its edit show up on the next read?

Try the same deadline with [Alice's $3 fee in Python](../raft/python-replay.md).
Then [link a Rust application](../raft/rust.md) to the SDK and
[read through two receipts](../raft/rust-replay.md).

To host a voter, install `protoc` and the development libraries for
protobuf and zlib 1.2.9 or later. The Java bridge needs them too.
Configure with `-DQUORUMKIT_BUILD_RAFT_PEER=ON` and install
the SDK again. Use `find_package(QuorumKit CONFIG REQUIRED COMPONENTS RaftPeer)`
and link `QuorumKit::RaftPeer`. The peer shares packet and disk formats
with the braft adapter. This build skips the adapter and its headers. Include
[`<quorumkit/raft/peer.hpp>`](https://github.com/bringhurst/quorumkit/blob/master/api/cpp/include/quorumkit/raft/peer.hpp)
in C++ or [`<quorumkit/raft/peer.h>`](https://github.com/bringhurst/quorumkit/blob/master/api/c/include/quorumkit/raft/peer.h)
in C. For the [three-process examples](../raft/processes.md), also set
`-DQUORUMKIT_BUILD_TRANSPORT=ON` and install the TLS tools below.

Using your own transport? Follow [A's request to B](https://github.com/bringhurst/quorumkit/blob/master/tests/c/raft/peer.c)
in `Three`. Each voter owns a directory. The host drives the clock,
authenticates senders and applies each command before sending replies.
Keep each call ticket until its reply or timeout. Reopening A gives it
a fresh set of tickets.

To [lose Alice's write receipt](../abd/c.md#can-bob-finish-an-interrupted-write-in-c),
link `QuorumKit::AbdSimulation` and include `<quorumkit/abd/simulation.h>`.

To [try a Paxos ballot](../paxos/takeover.md), link `QuorumKit::Paxos`.
To [pass a vote around a ring](../paxos/ring.md#restart-b-in-c), link
`QuorumKit::RingPaxos`.
The rest of this page is for the day you're changing the library itself.

## Check the Python code

Install [uv](https://docs.astral.sh/uv/getting-started/installation/).
From the checkout root, run the same checks as GitHub Actions. The first
command creates `.venv` and installs the versions in `uv.lock`.

```sh
uv run --locked ruff check api/python tests
uv run --locked ruff format --check api/python tests
uv run --locked black --check api/python tests
uv run --locked isort --check-only api/python tests
uv run --locked ty check --error-on-warning
uv run --locked mypy --strict
```

Use `uv run --locked ruff check --fix api/python tests` to sort imports.
Run `uv run --locked ruff format api/python tests` to format the code.
Check the diff. Keep the code readable with both Ruff and Black.

After `./test.sh` builds the storage examples and the scheduler, run the
history checks. Use the installed SDK above to check the wheel.

```sh
uv run --locked pytest tests/simulation/storage
./api/python/test.sh "$HOME/.local/quorumkit/lib"
```

The wheel run copies the examples outside the checkout. It checks their
types against the installed package and runs pytest with warnings as
errors. The live voter and SWIM cases run when the SDK includes those
libraries. See [the Python guide](../raft/python.md) for the voter setup.

## Connect two peers over TLS

Who answered Alice's request? A route ties a name to a public certificate.
The transport checks the certificate on each connection and matches the
reply to the group, both names and the call number. The driver checks
what the reply means.

Install the Boost headers (1.83 or newer) and OpenSSL 3.5 or newer with
ML-DSA-65 and both [hybrid groups][policy]. Use a patched release.
The tests need the `openssl` command and Python 3.11 or newer.

```sh
cmake -S . -B build -DQUORUMKIT_BUILD_TRANSPORT=ON
cmake --build build --target transport_c
ctest --test-dir build -R '^transport_c$' --output-on-failure
```

Build and install the SDK as above. Link `QuorumKit::Transport` and include
[`<quorumkit/transport.h>`][transport]. The library uses TLS 1.3 and checks
for `X25519MLKEM768` or `SecP384r1MLKEM1024` before exchanging packets.
Each new connection runs a full handshake. The transport disables early
data and resumption.

Give each peer a private directory owned by its service account. Give
each group a unique name and each peer a separate listening address.
For a local test, put these two lines in `peers` in both directories:

```text
127.0.0.1 7401 a.pem New York
127.0.0.1 7402 b.pem London
```

Use a numeric IP address, a port, a certificate filename and the name
of the peer. End every line with a newline. On each host, generate a
fresh key and self-signed certificate. Here's the command for London:

```sh
umask 077
openssl req -new -x509 -newkey ML-DSA-65 -noenc -days 1 -subj /CN=London \
  -addext basicConstraints=CA:FALSE -keyout identity.key -out b.pem
```

Use `a.pem` and `/CN=NewYork` on the other host. Keep `identity.key` on
its host. Install both public certificates on each host through a trusted
channel. The roster names the key holder. Keep the clocks in sync for
certificate checks. Plan renewal before expiry. Stop and reopen the
transport with the new roster and keys to drop old connections.

Follow [`RoundTrip`][round] through a pair of simultaneous calls. Keep
one thread driving `quorumkit_transport_next` for each open handle.
The transport copies outgoing packets. Copy an incoming packet before
the next wait if another thread will use it. Match each send to one
reply or failure. A timeout or cancellation leaves the remote outcome
unknown. Let the protocol decide whether to try again.

If time spent in the host queue uses up the call budget, call
`quorumkit_transport_expire` on the sender. Keep driving `next` for
the result. The transport releases the packet before reporting the
timeout. In `Retry`, London stops reading a 68 MiB write. New York
can queue a second one as soon as it gets the first timeout. To drop
the result too, call `quorumkit_transport_cancel`. Keep driving I/O
so the socket can return its buffer.

The roster holds up to 512 peers. A packet can carry 68 MiB. Incoming
and outgoing calls have separate limits of 1,024 connections, eight
per peer and 128 MiB of packet buffers. Leave room for TLS, sockets
and the current event. A full queue can refuse a send or drop a connection.
Run `Congestion` in the same test to see the ninth call refused.

In `api/java/`, run `./gradlew build -Ptransport=true` and `./test-guide.sh`
to start [three Java voters](../java/correction.md#three-voters-in-separate-processes).
Use `org.quorumkit.raft.Transport.tls(keys, timeout)` for Raft. For an ABD
or Paxos client, use `org.quorumkit.transport.Transport.tls(keys, timeout)`
and name the peers `0`, `1` and so on in the roster. Give each group its
own name and each local route its own listening address. The client closes
its route when it stops. Bind again to load new keys.

For your own request and reply protocol, [bind a TLS endpoint][java-tls].
Return a stage from the receiver and complete it when the reply is ready.
The Java queues allow up to 1,024 calls and 128 MiB each for outgoing
packets, requests in the receiver and replies going to callers. Finish
receiver stages even if the caller has gone away. A late reply expires.

[java-tls]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/main/java/org/quorumkit/transport/Tls.java
[policy]: https://github.com/bringhurst/quorumkit/blob/master/AGENTS.md#require-hybrid-post-quantum-cryptography
[transport]: https://github.com/bringhurst/quorumkit/blob/master/api/c/include/quorumkit/transport.h
[round]: https://github.com/bringhurst/quorumkit/blob/master/tests/c/transport.c

## Check a Java change

With the [Java build tools](../java/correction.md#getting-started), run
`cd api/java`, `./gradlew build` and `./test-guide.sh`. The build checks
Javadoc, runs Error Prone, the Checker Framework, SpotBugs and Spotless,
then runs tests against the standalone JAR. The guide runs the programs
on the site and checks their output. Use `./gradlew spotlessApply` to
format Java sources, Javadoc examples and guide programs. Import each
class or static member by name. Keep dependency versions in the
[catalog](https://github.com/bringhurst/quorumkit/blob/master/api/java/gradle/libs.versions.toml).

In `api/java`, run `./gradlew zookeeperInterop` to [exchange Zab packets](../zab/index.md#try-the-apache-packets)
with Apache ZooKeeper's Java classes. Run `./gradlew stockZooKeeperInterop`
to start one voter and [replay its log](../zab/index.md#replay-a-stock-zookeeper-log).
Both checks need Elan and JDK 25.

## Recover a stock etcd log

Dave has asked why the National Goose Registry still lists him as a
goose. The database on disk does say Dave. Could the Raft log tell a
different story? Run the
[Stock etcd interop workflow][etcd-ci] locally with Elan and Go 1.26 or
later. Only this check needs the [etcd modules][etcd-modules].

```sh
./tests/interop/raft/etcd/test.sh
```

The [test][etcd-test] starts one stock etcd voter and a client on loopback.
It writes `Dave` to `/registry/1042/name`, stops the server and saves a
copy of the database. After a restart the client writes two more names.
The first contains `Steve`, a zero byte and `鵝`. A reader that stops
at the zero byte would lose the last character. The second is `Shirley`.

[Lean][etcd-replay] gets the first log and the new entries from etcd's
write-ahead log. It runs the election and predicts the commit index from
the one voter's disk. A simulated follower rejects a wrong previous term,
receives a short batch and gets a second chance at the whole batch. It
should need just the last entry on the retry.

The test compares the term, vote, commit index and every entry with etcd's
log. It opens two copies of the old database in turn. With the first log,
the client still reads `Dave`. With the log rebuilt by Lean, the client
reads all three versions at their original revisions.

This checks a disk handoff for one voter. The Go test handles etcd's disk
format. The append requests stay in Lean. Live peer traffic, snapshot
transfer and mixed quorums are outside this test.

[etcd-ci]: https://github.com/bringhurst/quorumkit/blob/master/.github/workflows/etcd.yml
[etcd-modules]: https://github.com/bringhurst/quorumkit/blob/master/tests/interop/raft/etcd/go.mod
[etcd-replay]: https://github.com/bringhurst/quorumkit/blob/master/tests/interop/raft/etcd/Replay.lean
[etcd-test]: https://github.com/bringhurst/quorumkit/blob/master/tests/interop/raft/etcd/stock_test.go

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

For a suspected race, use Clang with TSan and the same protobuf packages.
On Linux, build the pinned Lean release with `-DUSE_MIMALLOC=OFF` as CI
does. TSan can then see memory reuse through the system allocator. The
live voter tests race cancellation on the caller's thread against a
write on the voter thread. Run them with the rest of the native tests:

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

## Try a SWIM probe

Pass `-DQUORUMKIT_BUILD_SWIM=ON` to include the detector. Link
`QuorumKit::SwimC` in [C](../swim/c.md) or `QuorumKit::Swim` in
[C++](../swim/cpp.md). Check the exports in `api/c/swim-abi.txt`.
Set `QUORUMKIT_BUILD_SWIM=ON` in the environment for `./test.sh` and
the sanitizer scripts. Pass `-DTEST_SWIM=ON` to the [installed consumer
build](./package.md) to require the detector and run both printer examples.

In `api/java/`, run `./gradlew build -Pswim=true` and `./test-guide.sh`
to check [the Java probe](../java/probe.md). The default build checks
that opening a detector fails with the missing build flag in the message.

Run `./api/python/test.sh build/swim-sdk/lib` with the SDK from
[the Python probe](../swim/python.md). The wheel tests check the
full timer schedule and read a saved packet after its sender closes.

Run `./api/rust/test.sh build/swim-sdk/lib` with the same SDK. It
checks the crate with the `swim` feature and runs [the Rust printer
probe](../swim/rust.md) from a separate Cargo project.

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

Which desk took over when the leader lost power?
The [observability example](https://github.com/bringhurst/quorumkit/tree/master/api/cpp/examples/observability)
samples `ReplicaView` on either side of an election and passes the
samples to a reporting thread. Only the example needs spdlog and
OpenTelemetry. [Time a request in Java](../java/telemetry.md) and compare
the two reports. To time a change, [check the benchmark history](../benchmarks.mdx)
and measure both revisions on your own machine.
