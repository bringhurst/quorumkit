# Simulate a cluster

Install Elan, CMake, a C++20 compiler, and protobuf with `protoc`. Run these
commands from a QuorumKit checkout:

```sh
cmake -S . -B build -DQUORUMKIT_BUILD_BRAFT_COMPAT=ON
cmake --build build
./build/quorumkit_driver_simulation 42
```

The simulator starts three voters on a virtual network. It commits an
entry, isolates the leader, and lets the other voters elect a new leader.
It restarts the old leader from disk and checks that the new leader repairs
the conflicting suffix. It stops a learner after it writes entries to disk
and before the leader gets its reply. The change expires without changing
the voter list. The learner restarts from its log. A retry replaces a voter
with the learner and a new write reaches it. The new voter takes over as leader and commits
another write. It starts a second voter change and crashes after committing
the joint record. A follower recovers the joint configuration from disk.
The surviving voters elect a leader, finish the change, and commit a write.

The seed controls election jitter and network delay. The simulator runs the
scenario twice and checks that both runs produce the same event trace. It
checks that each term has only one leader, including leaders that have not
become ready to take writes. A partition can leave leaders in different
terms at the same time.

A failure prints the seed and recent events. Run the same seed with
`--trace` for the full trace. It records each request and reply by RPC
number, with the chosen delay and any drop or timeout.

Use `./build/quorumkit_driver_simulation 42 --faults --trace` to replay a
fault schedule. This runs a separate scenario. Requests and replies can
be lost, delayed, or duplicated independently. The network can isolate
one replica, split into two groups, or block individual directions. The
seed chooses when to stop and reopen replicas around elections, writes,
and a voter change. Each run heals the network and checks that a new
write reaches the current voters. CI runs the configured seeds on each
change and a larger set each night.

Run `ctest --test-dir build -R '^quorumkit-simulation-interrupted-cut$' -V`
on Linux or macOS. This variant writes the isolated leader's conflicting
suffix to two segments. The successor sends an append across the healed
network. A sync fails after the first segment is removed. The replica
sends no reply and must reopen. The next append repairs the surviving
old suffix. The replica applies the committed entries and skips both
uncommitted writes.

Run `./build/quorumkit_driver_simulation 42 --snapshot --trace` to test
compaction with a lost reply. A follower catches up and takes a snapshot.
The network drops its acknowledgment. The leader needs that follower for
the next write. The test checks that the write commits in the same term.

The same run replaces a voter through snapshot catch-up. The first leader
stops after the learner stages its files. The successor offers a newer snapshot. The
learner rejects the old completion while the newer install is pending.
It publishes and restores the newer snapshot, joins the voter set, then
reopens and applies another write.

Run `./build/quorumkit_driver_simulation 42 --clients --trace` to check
client history for a single register. The simulated host responds to a
write when its entry applies. It reads the local register after applying
a no-op barrier, collecting fresh quorum replies, or checking a lease.
The checker places all three kinds of reads and the writes in one
sequential history. It checks the returned values and the order of calls
that did not overlap. A write with no reply can take effect.

All replicas use the same virtual clock. Each voter waits 80 ms after
leader contact or restart before voting. The leader can serve a local
read for 40 ms from the time it sent the appends that confirmed its
lease. The test isolates the leader, reads during the lease, and checks
that the lease expires. A fresh quorum read stays pending during the
partition. The next leader serves both kinds of reads.

Run `./build/quorumkit_driver_simulation 42 --disjoint --trace` to replace
all three voters. The old leader crashes after committing the joint
configuration and before its final configuration reaches the new voters.
The surviving voters finish the change. The crashed leader reopens on
the old side of a partition. The new voters elect a leader on their own
and apply a new write after the write from the old configuration.
That leader takes a snapshot and changes back to the original voters.
They catch up from the snapshot, reopen with the final configuration
from the suffix, and write in a new term without the middle voters.
A follower takes a second snapshot from that state. It reopens at the
new base with the original voters and applies another write in order.

Run `./build/quorumkit_driver_simulation 42 --competing --trace` to start
one voter change on an isolated leader. After the leader crashes, the
old majority elects a successor and starts a different change. The
isolated replica reopens with its joint configuration and repairs the
log when the partition heals. The schedule checks applied entries and
the client history across both changes.

Add `--pipeline` to run with up to three outstanding appends to each
follower and one entry per batch. The client scenario checks that two
appends actually overlap. The same seed reproduces the schedule when
replayed with the flag. The nightly runs cover both settings.

The simulator uses the same driver and disk codecs as the live adapter.
It runs without a network listener. The scripted run checks repair of a
partial record header. Disk fixtures also check a cut between segment
removals and reopen between snapshot publication and log editing. These
cases do not model which writes survive a power loss.

Run `ctest --test-dir build -L simulation` to run the configured seeds. See
[Build](./index.md#build) for the other test commands.
