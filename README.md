# QuorumKit

QuorumKit is an experimental library for building replicated state machines
and atomic registers. It runs protocol rules written in Lean. Use Raft or
Paxos to agree on a sequence of commands, or ABD to read and write a
single value.

[Choose a language][apis] to run your first example:
[C][c], [C++][cpp], [Java][java], [Python][python] or [Rust][rust].

## Example: Can a new ballot change the winner?

In this example, you'll use QuorumKit's BPCon rules to check which
names can go on a second ballot when one of four voters may lie.

The shop holds a vote to name the Moon. A, B and D vote for *Steve*.
B takes the only receipt home. C approved Steve and never voted.
Can the next ballot include *Shirley*? What if C forgets its approval?

Install [Elan](https://github.com/leanprover/elan) and run these commands
from the checkout root. Elan reads the Lean version from `lean-toolchain`.

```sh
lake build QuorumKit.BPCon.Acceptor
lake env lean --run lean/examples/bpcon/Witness.lean
```

```text
Steve: true
Shirley: false
Steve after C forgets: false
```

A and D both report votes for Steve. That rules out Shirley. A and C
remember approving Steve, so at least one is telling the truth. Erase
C's approval and A is the only witness left. Now the shop has too
little evidence to put Steve back on the ballot.

[Read the three voters' records][bpcon] or [change an approval and run
the example again](lean/examples/bpcon/Witness.lean).

## Which protocol fits?

| Protocol | What the shop needs | Who can fail? | Maturity and scope |
| --- | --- | --- | --- |
| [ABD][abd] | Read or replace one name | Servers and clients can crash | Persistent register and Java client for one or many writers |
| [Raft][raft] | Apply orders in sequence and replace voters | Peers can crash | Replicated log with snapshots, membership changes and [stock braft interop][braft] |
| [Classic, Multi and Flexible Paxos][paxos] | Decide a slot or run a log with different voting sets | Peers can crash | Fixed-group log with checkpoints, fresh reads and a Java client |
| [Fast Paxos][fast] | Let customers propose directly | Voters can crash and votes can split | One-slot experiment with classic recovery |
| [Ring Paxos][ring] | Pass a vote along a route | A relay or voter can crash | One-slot unicast experiment |
| [Zab][zab] | Deliver page edits in order | Voters can stop | Lean model of broadcast in one synchronized epoch |
| [BPCon][bpcon] | Check a winner when voters can lie | Up to `f` faulty voters among `3f + 1` | One-slot experiment with voters and an offline verifier |
| [SWIM][swim] | Ask a neighbor to try the printer | A message can get lost or an observer can pause | [Lean](https://quorumkit.org/docs/swim/detector), [C](https://quorumkit.org/docs/swim/c), [C++](https://quorumkit.org/docs/swim/cpp), [Java](https://quorumkit.org/docs/java/probe), [Python](https://quorumkit.org/docs/swim/python), [Rust](https://quorumkit.org/docs/swim/rust) |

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

The [language APIs](api/) share a native library that runs the compiled
[Lean rules](lean/README.md). A host provides storage, transport and timers.
Simulations use in-memory disks and a virtual clock so you can
[cut power between a disk write and a reply][crash].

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

Install Elan, CMake 3.24 or newer, a C11 compiler and a C++20 compiler.
The native tests also check the Lean proofs and examples.

```sh
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure
```

The [Python][python] and [Rust][rust] guides show how to install the
matching SDK and run a three-voter Raft simulation.

For Java, add JDK 25, Ninja, `protoc` and the protobuf development library.
The Gradle build compiles its own native bridge.

```sh
cd api/java
./gradlew build
./test-guide.sh
```

[Install the SDK or enable BPCon][build] · [Compare protocols][guide] · [Browse benchmarks][benchmarks]

[abd]: https://quorumkit.org/docs/abd
[agreement]: https://quorumkit.org/docs/protocols/bpcon#what-can-ada-announce
[apis]: https://quorumkit.org/docs/api
[benchmarks]: https://quorumkit.org/docs/benchmarks
[bpcon]: https://quorumkit.org/docs/bpcon
[braft]: https://quorumkit.org/compat/braft/
[build]: https://quorumkit.org/docs/how-to/build-and-test
[c]: https://quorumkit.org/docs/api/c
[cpp]: https://quorumkit.org/docs/tutorials/first-replica
[crash]: https://quorumkit.org/docs/explanation/testing-architecture
[fast]: https://quorumkit.org/docs/paxos/fast
[guide]: https://quorumkit.org/docs/protocols
[java]: https://quorumkit.org/docs/java/first-order
[paxos]: https://quorumkit.org/docs/paxos
[proof]: https://quorumkit.org/docs/explanation/raft-proof-guide
[python]: https://quorumkit.org/docs/raft/python
[raft]: https://quorumkit.org/docs/raft
[receipt]: https://quorumkit.org/docs/bpcon/receipt#check-a-receipt-offline
[ring]: https://quorumkit.org/docs/paxos/ring
[rust]: https://quorumkit.org/docs/raft/rust
[swim]: https://quorumkit.org/docs/swim
[zab]: https://quorumkit.org/docs/zab
