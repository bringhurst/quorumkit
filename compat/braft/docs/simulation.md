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
scenario twice and checks that both runs produce the same event trace.

The simulator uses the same driver and disk codecs as the live adapter. It
runs without a network listener. It checks recovery from a partial record
header. A disk fixture also reopens after snapshot publication and before
the log edit. It checks both a matching and a conflicting suffix. These
cases do not model which writes survive a power loss.

Run `ctest --test-dir build -L simulation` to run the configured seeds. See
[Build](./index.md#build) for the other test commands.
