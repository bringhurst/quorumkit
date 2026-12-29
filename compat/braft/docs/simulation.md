---
sidebar_label: Replay a failure
---

# Crash the same machine twice

The north office takes a snapshot. Its last reply to the leader goes
missing. The leader sends the same append again. The north office has
already thrown away the entry it needs to check.

Will the leader keep backing up through entries that no longer exist?
Try losing that particular reply twice.

Give the simulator a seed. It controls election jitter and packet delays,
so we can replay the same events on one laptop. You'll need [the build
tools](./index.md#build), including protobuf. You won't need a listener
or spare machines.

```sh
cmake -S . -B build -DQUORUMKIT_BUILD_BRAFT_COMPAT=ON
cmake --build build --target quorumkit_driver_simulation
./build/quorumkit_driver_simulation 42 --snapshot --trace
```

Watch a follower apply an entry and take a snapshot. With its reply
missing, the leader doesn't know how far it got. Now the other follower
goes offline. Can the leader still commit the next write **in the same
term**? Watch where it [tries the next append](/docs/explanation/snapshots).

For the next failure in `--snapshot`, let a learner stage an image
and kill the sender. Its successor offers a newer image. When the old
download finally completes, it mustn't displace the new one. The
learner restores the new image once, joins the group, reopens, and
applies another write.

## Pick your disaster

Keep the seed and replace `--snapshot` with one of the flags below.
Each scenario runs twice and compares traces. A failure prints the seed
and recent events so you can rerun it with `--trace` to see the RPC
numbers, delays, drops, and timeouts.

| Flag | Look for |
| --- | --- |
| None | Three voters. Isolate the leader, repair its conflicting suffix on return, time out a learner after its write, retry, and crash during a joint change. One leader per term, even before it's ready to write. |
| `--faults` | Drop, duplicate, and delay requests and replies independently. Cut one direction, partition, stop, reopen. Heal and require a new write on the current voters. |
| `--disjoint` | Replace everybody. Lose the leader after joint commit. Finish the change, take a snapshot, bring back the original voters, then take a second snapshot and reopen. |
| `--competing` | Two leaders in different terms try different changes. Repair the abandoned joint entry and check the client history. |
| `--clients` | Mix barrier, quorum, and leased reads with writes to one register. A write with a lost reply may count. Can you [order the answers](/docs/explanation/client-history)? |

Try `--clients` twice, first with the usual one request at a time.
It gives the leader a 40 ms lease and the voters an 80 ms wait on one
clock. Watch the leader serve a read immediately after isolation. Once
the lease expires, a quorum read stays pending on the isolated leader.
The successor serves both kinds of read.

Now add `--pipeline` for three outstanding one-entry appends per follower.
The client test checks they actually overlap. Nightly CI tries 128 seeds
× 5 modes × 2 pipeline settings. That gives 1,280 schedules.

## Cut power during repair

Two old segments at the north office conflict with the new leader's
log. Remove the first. Now fail the sync before removing the second.
Can the follower acknowledge the repair?
On Linux or macOS, run:

```sh
cmake --build build
ctest --test-dir build -R '^quorumkit-simulation-interrupted-cut$' -V
ctest --test-dir build -L simulation --output-on-failure
```

The first test checks that the failed repair sends no reply. On reopen
the follower repairs the other segment and skips both abandoned writes.
The full suite also exercises torn headers and a stop between image
publication and log editing.

The simulator uses the live adapter's driver and disk codecs. Your
filesystem decides which bytes actually survive a power cut. That's why
we [rehearse the handoff](./handoff.md) on a copy of the real stores.
