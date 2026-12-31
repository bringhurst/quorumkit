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

## Which reply survives D's restart?

Stop learner D after it saves the new image and before the reply
reaches the sender. D restarts with a fresh application. How many
times will it load the same image?

```sh
./build/quorumkit_driver_simulation 42 --held-reply --pipeline --trace
```

Look for these events in the trace. The first column counts virtual
milliseconds. Events with the same time run in the order shown.

```text
483 d reject old snapshot completion
488 d restore snapshot at 5
488 d hold install reply at 5
488 d restore snapshot at 5
488 d open generation 2
488 d release install reply at 5
518 d restore snapshot at 5
518 d open generation 3
```

D rejects the old download at 483. It activates the newer cut once on
each open. The reply was already on its way when D stopped. The sender
still has the original call, so it can count that reply. After the
voter change D reopens a second time and applies the next write.

## Which range does D ask for twice?

Run the same two downloads one range at a time. D uses the file reader
and stage writer from the live worker. Lose the second reply for each
copy of `commands`. Which byte starts the next request?

```sh
./build/quorumkit_driver_simulation 42 --ranges --pipeline --trace
```

The simulator asks for eight bytes per range. It charges two virtual
milliseconds for each step and ten more before a retry. The other voters
can run during the wait. Look for the first lost reply:

```text
276 d fetch offset 0
278 d fetch offset 8
278 d lose reply at offset 8
290 d retry offset 8
292 d fetch offset 16
```

Offsets start at zero. D asks for byte 8 again and checks the reply
against the lost copy before advancing to 16. The two files end at 42
and 67 bytes. D closes each file before sealing its directory. At 583
D rejects the first download. After promotion the simulator checks
that both readers have closed and only the newer image remains on D.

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
