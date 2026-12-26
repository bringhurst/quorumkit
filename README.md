# QuorumKit

Ada pays a dollar to rename the Moon *Steve*. The cashier loses power
just as the printer starts. Can the next cashier sell the same drawing to Bo?

QuorumKit is an experimental library for replicated state machines and
atomic registers. Run the protocol rules in Lean, drive replicas from C++
or Java, then [pull the plug between a disk write and a reply][crash].

## Try one drawing

Four voters run the shop. One can lie. A, B and D vote for Steve. B leaves
with the only receipt. C approved Steve and never voted. Can the next
cashier put Steve back on the ballot? What if C forgets its approval?

Install [Elan](https://github.com/leanprover/elan) and run this from the
checkout root. Elan reads the Lean version from `lean-toolchain`.

```sh
lake build QuorumKit.BPCon.Acceptor
lake env lean --run lean/examples/bpcon/Witness.lean
```

```text
Steve: true
Shirley: false
Steve after C forgets: false
```

A and C both remember approving Steve. At least one is telling the truth.
Erase C's approval and A is the only witness left. D approved Shirley.
[Work through the three notebooks][bpcon] to see how D could vote for Steve.
In [the example](lean/examples/bpcon/Witness.lean), give D `[steve]` in place of
`[shirley]`. Which `#guard` will fail?

## Which protocol fits?

| Protocol | What the shop needs | Who can fail? | Maturity and scope |
| --- | --- | --- | --- |
| [ABD][abd] | Read or replace one name | Servers and clients can crash | Persistent register and Java client for one or many writers |
| [Raft][raft] | Apply orders in sequence and replace voters | Peers can crash | Replicated log with snapshots, membership changes and [stock braft interop][braft] |
| [Classic, Multi and Flexible Paxos][paxos] | Decide a slot or run a log with different voting sets | Peers can crash | Fixed-group log with checkpoints, fresh reads and a Java client |
| [Fast Paxos][fast] | Let customers propose directly | Voters can crash and votes can split | One-slot experiment with classic recovery |
| [Ring Paxos][ring] | Pass a vote along a route | A relay or voter can crash | One-slot unicast experiment |
| [BPCon][bpcon] | Check a winner when voters can lie | Up to `f` faulty voters among `3f + 1` | One-slot experiment with voters and an offline verifier |

## How the pieces fit

```text
Java clients and simulations
          │  Foreign Function & Memory API
          ▼
    C++ bridge and drivers  ◄── host storage, packets and timers
          │
          ▼
        C API     ◄── C, Python and Rust callers
          │
          ▼
   Lean rules     ◄── Lean history proofs
```

The native library runs the compiled rules. [Crash a Raft leader in Python](https://quorumkit.org/docs/raft/python)
or [read the ABD sign after a power cut](https://quorumkit.org/docs/abd/python)
with an installed wheel and the matching SDK.
Find [all five language APIs and their examples](api/) in one place.

## What gets checked?

Lean proves [agreement on committed Raft entries][proof] and
[linearizable ABD reads and writes][abd]. For Paxos and BPCon, follow
[the proof that two receipts name the same winner][agreement]. The host
must authenticate senders and save votes to stable storage before replying.

Tests explore small failure schedules, replay seeded runs and check
recovery across languages. Each search covers its stated model. The
network, disk, native bindings and cryptographic libraries sit outside
the proofs. Progress needs enough peers to communicate and a chance to
finish a round.

[Check a BPCon receipt offline][receipt] with OpenSSL 3.5 or later. Each
voter signs the same statement with Ed25519 and ML-DSA-65. Both signatures
must pass. The host protects the keys and authenticates peer connections.

## Build and test

For C and C++, add CMake 3.24 or newer, a C11 compiler and a C++20 compiler.
The test run also checks the Lean proofs and examples.

```sh
cmake -S . -B build
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure
```

[Run a Raft till in Rust](https://quorumkit.org/docs/raft/rust) or
[restart an ABD register](https://quorumkit.org/docs/abd/rust).
Both examples link the [packaged crate](api/rust/) to the installed SDK.

For Java, add JDK 25, Ninja, `protoc` and the protobuf development library.
The Gradle build compiles its own native bridge.

```sh
cd api/java
./gradlew build
./test-guide.sh
```

Next, [install the C++ library or enable BPCon][build], [crash a Java
leader][java] or [compare takeover costs across revisions][benchmarks].
The [protocol guide][guide] asks what three computers can still agree
on after you unplug one of them.

[abd]: https://quorumkit.org/docs/abd
[agreement]: https://quorumkit.org/docs/protocols/bpcon#what-can-ada-announce
[benchmarks]: https://quorumkit.org/docs/benchmarks
[bpcon]: https://quorumkit.org/docs/bpcon
[braft]: https://quorumkit.org/compat/braft/
[build]: https://quorumkit.org/docs/how-to/build-and-test
[crash]: https://quorumkit.org/docs/explanation/testing-architecture
[fast]: https://quorumkit.org/docs/paxos/fast
[guide]: https://quorumkit.org/docs/protocols
[java]: https://quorumkit.org/docs/java/lost-leader
[paxos]: https://quorumkit.org/docs/paxos
[proof]: https://quorumkit.org/docs/explanation/raft-proof-guide
[raft]: https://quorumkit.org/docs/raft
[receipt]: https://quorumkit.org/docs/bpcon/receipt#check-a-receipt-offline
[ring]: https://quorumkit.org/docs/paxos/ring
