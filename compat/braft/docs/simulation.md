---
sidebar_label: Replay a failure
---

# Crash the same machine twice

Even better, crash it at the same *instruction in the story*. You need
[the build tools](./index.md#build), including protobuf. No listener. No spare
machines. Your laptop is about to suffer a very localized network outage.

```sh
cmake -S . -B build -DQUORUMKIT_BUILD_BRAFT_COMPAT=ON
cmake --build build --target quorumkit_driver_simulation
./build/quorumkit_driver_simulation 42 --snapshot --trace
```

Watch a follower apply an entry and take a snapshot. Drop its reply.
Isolate the other follower. Can the leader still commit the next write
**in the same term**? [Here's the trick.](/docs/explanation/snapshots)

Next, a learner stages an image and the sender dies. The successor
offers a newer one. The old completion must lose. The learner restores
the new image once, joins the group, reopens, and applies another write.

## Pick your disaster

Replace `--snapshot` with one of these. The seed controls election jitter
and packet delay. Each scenario runs twice and compares traces. A failure
prints the seed and recent events. `--trace` shows the RPC numbers, delays,
drops, and timeouts.

| Flag | Look for |
| --- | --- |
| None | Three voters. Isolate the leader, repair its conflicting suffix on return, time out a learner after its write, retry, and crash during a joint change. One leader per term, even before it's ready to write. |
| `--faults` | Drop, duplicate, and delay requests and replies independently. Cut one direction, partition, stop, reopen. Heal and require a new write on the current voters. |
| `--disjoint` | Replace everybody. Lose the leader after joint commit. Finish the change, take a snapshot, bring back the original voters, then take a second snapshot and reopen. |
| `--competing` | Two leaders in different terms try different changes. Repair the abandoned joint entry and check the client history. |
| `--clients` | Mix barrier, quorum, and leased reads with writes to one register. A write with a lost reply may count. Can you [order the answers](/docs/explanation/client-history)? |

`--clients` uses a 40 ms lease and 80 ms voter wait on one clock. Read
immediately after isolation, let the lease expire, and leave a quorum
read pending. The successor serves both kinds of read.

Add `--pipeline` for three outstanding one-entry appends per follower.
The client test checks they overlap. Nightly CI tries 128 seeds × 5 modes
× 2 pipeline settings. That's 1,280 chances to ruin somebody's evening.

## Cut power during repair

On Linux or macOS:

```sh
cmake --build build
ctest --test-dir build -R '^quorumkit-simulation-interrupted-cut$' -V
ctest --test-dir build -L simulation --output-on-failure
```

The first test fails a sync after removing one of two conflicting segments.
No reply. Reopen, repair the other segment, and skip both abandoned writes.
The suite also exercises torn headers and a stop between image publication
and log editing. The simulator uses the live adapter's driver and disk
codecs. Your disk decides which bytes actually survive a power cut.
