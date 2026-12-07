# First cluster

Install Elan, CMake, a C++20 compiler, and protobuf with `protoc`. Run these
commands from a QuorumKit checkout:

```sh
cmake -S . -B build
cmake --build build
./build/quorumkit_driver_simulation 42
```

The simulator starts three voters on a virtual network. It commits an
entry, isolates the leader, and lets the other voters elect a new leader.
It restarts the old leader from disk and checks that the new leader repairs
the conflicting suffix. It then replaces a voter with a learner and checks
that a new write reaches the learner.

The seed controls election jitter and network delay. The simulator runs the
scenario twice and checks that both runs produce the same event trace.

See [Build and test](../how-to/build-and-test.md) for the full test commands.
