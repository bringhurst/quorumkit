---
sidebar_label: Cut power before a flush
description: Drive three Raft voters with a virtual clock and check their replies after a crash.
---

# When can the south office acknowledge a write?

A follower can acknowledge an append once the entries survive restart.
A job in a disk queue can disappear on power loss.

Alice runs the north office of the National Goose Registry. File 1042
lists Dave as a goose. Dave inspected Steve. Alice sends the correction
to the north office computer, A, which leads a group of three voters.

A saves Steve. The south office computer, B, queues the write. The packet
for the archive computer, C, gets stuck on the way. Can Alice tell Dave
that she fixed the file? Try cutting power to B before its disk job runs.

## Run three drivers in one process

Start at the checkout root on Linux or macOS with [Elan](https://github.com/leanprover/elan),
CMake 3.24 or newer, a C11 compiler and a C++20 compiler. Copy the
[example][host] into a temporary directory. It links the installed
`QuorumKit::Raft` and `QuorumKit::History` libraries. Keep this shell open.

```sh
work=$(mktemp -d)
cmake -S . -B "$work/build" -DBUILD_TESTING=OFF
cmake --build "$work/build" --parallel 4
cmake --install "$work/build" --prefix "$work/sdk"
cp -R api/cpp/examples/history "$work/example"
cmake -S "$work/example" -B "$work/run" -DCMAKE_PREFIX_PATH="$work/sdk"
cmake --build "$work/run" --target acknowledge
```

Run the driver with a host that waits for the disk. The program prints
its clock and events on standard error. Save the two committed readings
on standard output.

```sh
run="$work/run/acknowledge"
check="$work/sdk/bin/quorumkit-check-log"
"$run" flush > "$work/flush.log"
"$check" < "$work/flush.log"
```

```text
50 ms: north saved Steve, south queued Steve, archive packet delayed
50 ms: Alice has no reply
50 ms: south restarted without Steve
115 ms: archive replied Shirley
125 ms: north reopened with Shirley
agree on [0,1)
```

Two voters must save the correction before A can commit it. A loses
contact with both other offices. Alice has no answer when B loses power.
After B restarts, B and C elect C.

Bob at the south office copies Shirley from the next file by mistake.
The new leader saves that name with B. Restore the link and restart A.
The group agrees on the wrong name. Alice still has work to do.

The checker compares A's reading just before the power cut with C's
reading after the election. Log 7 counts names from offset zero. The
first reading ends after Dave. The second has Dave and Shirley. A Raft
leader also logs an entry to open its term. That entry takes a Raft
index and leaves the list of names alone.

## Change one rule

Let the host send a success reply as soon as B queues the disk job.
The driver never made that reply. The `queue` case in `PowerCut` makes
one up. Start with the same disk contents, timers and delivery order.

```sh
"$run" queue > "$work/queue.log"
"$check" < "$work/queue.log" || test "$?" = 1
```

```text
50 ms: north saved Steve, south queued Steve, archive packet delayed
50 ms: north replied Steve
50 ms: south restarted without Steve
115 ms: archive replied Shirley
125 ms: north reopened with Shirley
conflict at offset 1: reader 10 = 5374657665, reader 20 = 536869726c6579
```

The early acknowledgment gives A a majority on paper. Alice hears that
Steve committed. After the restart neither B nor C has the entry.
[Decode the two readings](../storage/readings.md) to see the two names
at offset 1. A real host must send only the reply that `CompleteAppend`
returns on success.

## Try the same outage during maintenance

Each run below waits for the disk. A stays isolated during the change.
Each check prints `agree on [0,1)`.

```sh
"$run" membership > "$work/membership.log"
"$check" < "$work/membership.log"
"$run" transfer > "$work/transfer.log"
"$check" < "$work/transfer.log"
"$run" snapshot > "$work/snapshot.log"
"$check" < "$work/snapshot.log"
```

| Run | What happens to the file? |
| --- | --- |
| `membership` | The ferry computer joins as D. C reads the four voters after the final configuration applies. An edit approved by the old list fails and adds no entry. |
| `transfer` | C hands leadership to B. C rejects a call in its old term. B takes Bob's write. |
| `snapshot` | C saves Dave in a snapshot. A restarts during installation and rejects the late download. The next download succeeds. A reopens with Dave and replays Shirley from the next log index. |

## What does the host control?

Follow `Registry::Run` in [flush.cpp][host]. `Open` gives each voter a
[driver][driver] and a `MemoryDisk`. The disk survives a driver restart
inside this process. Exiting the process loses every disk. For a live
voter, follow the [storage contract](../reference/storage.md).

`Until` jumps to the next timer deadline in virtual milliseconds. An
immediate tick starts the quorum timer for a joint configuration.
`Collect` moves outgoing requests into a queue. `Drain` delivers each
one and gives the reply and original token back to the sender. `PowerCut`
sets aside A's packet for C. C rejects it after the election. The old
token cannot complete a new request after A restarts.

The [replay][replay] checks the client replies, virtual times and exact
record bytes on these schedules. The [commit rule](commit.md) explains
why a majority matters. The [crash model](crash-cuts.md) states which
writes survive a failure. A live host must also authenticate packets,
serialize driver events and publish each complete snapshot before it
truncates the log.

Remove the recordings and the SDK when you finish:

```sh
rm -r "$work"
```

[host]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/examples/history/flush.cpp
[driver]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/include/quorumkit/raft/driver.hpp
[replay]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/raft/flush.cmake
