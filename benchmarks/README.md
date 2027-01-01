# How much does “no” cost?

The Registry asks the front desk if it has heard from enough voters
to stay leader. The desk is a follower. It can say no without looking
at the list. Give it 16,384 peer IDs. Why does the same answer now
take so long?

The follower didn't even have a ballot to search. To find the missing
time, follow the question on its way *to* the follower. The C binding
built a Lean array, boxed every ID and cleaned up after the call.
We can put a price on that work by timing the two questions side by side.

## Try it

Install Google Benchmark (`libbenchmark-dev` on Ubuntu) and the
[build tools](../website/docs/how-to/build-and-test.md).

```sh
cmake -S . -B build-perf -DCMAKE_BUILD_TYPE=Release -DQUORUMKIT_BUILD_BENCHMARKS=ON
cmake --build build-perf --target quorumkit_benchmarks --parallel 4
./build-perf/benchmarks/quorumkit_benchmarks
```

Each row gives time per operation. The number in its name is the input
size. Add `--benchmark_filter=ContactArray` to isolate the cost of “no.”
Subtract the empty call for an estimate of the array conversion cost.

## How much evidence do two readers need?

Alice and Bob compare [two readings](../website/docs/storage/readings.md)
of log 7. Each reader has 4,096 receipts of 64 bytes each. Alice's
reading starts at offset 2,048. Bob's starts at 3,072. Each brings a
trusted copy of the earlier records. Change the last byte of Bob's
receipt at 2,048. Which copy shows the difference?

```sh
./build-perf/benchmarks/quorumkit_benchmarks \
  --benchmark_filter=CompactedLog --benchmark_repetitions=5 \
  --benchmark_enable_random_interleaving
```

The first number gives the records per reader. The second selects
`0` for agreement, `1` for the changed byte and `2` for that same
change with Bob's earlier records missing. Each timed call builds the
C descriptors, runs the checker and checks the result. The records
are already in memory. The counters count payload bytes per call.

| Case | `prior_bytes` | `suffix_bytes` | `missing_records` | Result |
| --- | ---: | ---: | ---: | --- |
| `4096/0` | 327,680 | 196,608 | 0 | Agree through offset 4,095 |
| `4096/1` | 327,680 | 196,608 | 0 | Conflict at 2,048 |
| `4096/2` | 131,072 | 196,608 | 3,072 | Ask Bob for `[0, 3072)` |

The conflicting record sits in Alice's suffix and Bob's trusted
prefix. Without Bob's prefix the checker stops before copying the
records into Lean. Agreement tells you how far the readings match.
Freshness needs its own evidence.

## How far can the front desk commit?

Now give the same peer the leadership. It has decisions to make about
all those other voters. Time a commit decision, then a whole conversation
with a follower.

- **`CommitSuffix`**. Three voters have 1,024, 512, and 0 entries. All
  are from the current term. How far can the leader commit? Entry 512.
  Each iteration repeats the decision on the same uncommitted suffix.
- **`JointCommit`**. The old voters are 1, 2 and 5. The new ones are
  1, 3 and 4. Start at committed index 7. Half the suffix is from term 2.
  Alice's correction starts term 3. Voters 1 and 3 have every entry.
  In `JointCommit/1024/0`, voter 2 has only the 512 older entries. Commit
  stays at 7. In `JointCommit/1024/1`, voter 2 saves one more entry. Both
  majorities now have the correction. Commit reaches 520. `term_bytes`
  counts the bytes of local terms passed to the C API per decision.
- **`FollowerCatchUp`**. Give the leader a log of 64-byte commands and
  the follower an empty one. Start the stopwatch at the first probe at
  the log tip. Stop when both have applied the leader's opening no-op.
  Batches carry up to 128 entries. Both drivers run in memory. A virtual
  clock skips the waits.

### How much of the suffix crosses into Lean?

With 16,384 pending entries, the driver passes 131,072 bytes of terms
by reference to C. The old call boxed every term and checked each
current-term entry for a majority. In one profile of `CommitSuffix/16384`,
506 of 590 samples in the benchmark were inside `hasQuorum`.

C still checks every term. It counts older entries during that pass
and sends Lean one eight-byte count. Lean builds the match table once
and searches for the last current-term entry with a quorum. The search
uses at most 15 quorum checks for 16,384 entries. [The proof](../lean/QuorumKit/Raft/History/Commit/Window.lean)
uses the term order and log end that C checks on each call.

```sh
./build-perf/benchmarks/quorumkit_benchmarks \
  --benchmark_filter='(ContactArray|CommitSuffix|JointCommit|FollowerCatchUp)' \
  --benchmark_repetitions=5 --benchmark_min_time=0.12s
```

Here are ten runs per library on one Apple M3 with macOS 27.3.1, Apple
Clang 21, Lean 4.36.0 and a Release build (`-O3 -DNDEBUG`). We ran five
samples with each library and repeated in reverse order. Each cell gives
the median and range in microseconds. Use CPU time for a decision and
elapsed time for catch-up. The drivers exchange requests in one process
and keep their logs in memory.

| Case | Full scan | Search |
| --- | ---: | ---: |
| `CommitSuffix/1` | 0.379 (0.371–0.393) | 0.229 (0.226–0.232) |
| `CommitSuffix/1024` | 259 (255–280) | 1.43 (1.39–1.61) |
| `CommitSuffix/16384` | 4,215 (4,118–5,238) | 8.14 (8.07–8.61) |
| `JointCommit/1024/0` | 158 (147–172) | 1.31 (1.27–1.48) |
| `JointCommit/1024/1` | 155 (148–172) | 1.35 (1.33–1.57) |
| `FollowerCatchUp/4096` | 7,387 (7,088–7,412) | 2,179 (2,102–2,256) |

### How many times does the front desk read one correction?

Run [WriteBurst](raft_burst.cpp) with one, three or five offices. The
four numbers give the voter count, corrections per burst, maximum
outstanding appends per follower and bytes per correction.

```sh
./build-perf/benchmarks/quorumkit_benchmarks \
  --benchmark_filter=WriteBurst --benchmark_repetitions=5
```

In `WriteBurst/3/64/1/64` Alice corrects 64 files starting at 1042.
Submit every change before delivering the first reply. Each follower
gets one entry. The next heartbeat carries the other 63. Check the
leader's application order and the work per burst:

* `log_saves` counts 64 calls to replace the leader's suffix in memory.
* `log_reads` counts 128 reads at the leader. The two followers share
  one copy of each entry. The local application reads it again.
* `append_requests` counts four requests. `payload_bytes` counts 8,192
  bytes of command data across those requests.
* `virtual_ms` counts the 100 ms until the heartbeat. The host jumps
  there as soon as it runs out of packets.

The Time column measures elapsed time from the first submission through
processing the last reply. The CPU column also includes opening and
closing the group, electing the leader and applying its opening barrier.
Every iteration starts with empty disks and the same delivery order.

We tried keeping the match vector in each replica and clearing it before
`CheckCommit`. On the same M3, ten runs of `WriteBurst/3/64/1/64` took
75.5 µs per burst (74.4 to 78.5) with a local vector and 75.7 µs (73.8 to
76.3) with reuse. The difference fits inside the run-to-run variation.
The driver keeps the vector local so a large voter list leaves no buffer
behind after a change.

### What piles up when the north office pauses?

Run `SlowOffice` on five voters. Submit 128 corrections of 4 KiB each
in one driver call. Hold the north office's packets for four heartbeats.
The other three followers keep replying. At 400 virtual ms, deliver
the waiting packets in send order. Stop when all five offices have
applied the last correction.

```sh
./build-perf/benchmarks/quorumkit_benchmarks \
  --benchmark_filter='(SlowOffice|WriteBurst|FollowerCatchUp|ReadBurst)' \
  --benchmark_min_time=0.11s --benchmark_repetitions=7 \
  --benchmark_enable_random_interleaving=true
```

The arguments give the target payload bytes per packet and the maximum
number of outstanding requests per follower. Each run delivers 2 MiB of
commands across four followers. `peak_payload_bytes` counts command
bytes in the delayed and outgoing packets before delivery. Count a
shared array once. Exclude headers, spare capacity and application data.
`virtual_ms` counts 100 ms per heartbeat. Elapsed time includes building,
counting and delivering the packets. All five stores use memory.

In a profile of `SlowOffice/65536/4`, 54 of 90 samples in the front
desk's heartbeat loop landed in `VolatileStorage::Read`. It read the same
payload for each follower. Each pass now keeps the first batch
of entries. A second follower can share that array if it needs the same
index and has the same space left in its window. Read-only followers
build their own packets. Every follower has its own address and reply ID.

Here are seven runs on the same M3. Each time is the median and range in
µs. The last column shows the peak KiB of commands in packets before and
after sharing. Each pair of runs sends the same bytes and takes the same
number of virtual ticks.

| Target KiB | Flights | Separate arrays | Shared array | Peak KiB |
| ---: | ---: | ---: | ---: | ---: |
| 16 | 1 | 558 (557 to 561) | 514 (507 to 522) | 64 to 32 |
| 16 | 4 | 551 (535 to 558) | 497 (492 to 507) | 112 to 80 |
| 64 | 1 | 357 (349 to 360) | 316 (311 to 321) | 256 to 128 |
| 64 | 4 | 347 (342 to 352) | 303 (300 to 307) | 448 to 320 |

With 64 KiB packets and four flights, the leader read the log 320 times,
down from 640. A delayed packet keeps its array alive through compaction.
[Drop the other follower's copy](../tests/cpp/raft/driver_replication_smoke.cpp)
then close the driver in `DrainAppendsBeforeSnapshotFallback`. The packet
still contains `one`.

### How long does Alice wait for the last correction?

Run the [disk benchmark](raft_disk.cpp) from the checkout root with
Google Benchmark and the [braft build dependencies](../compat/braft/docs/index.md).
Use a temporary directory on the disk you want to measure.

```sh
cmake -S . -B build-perf -DCMAKE_BUILD_TYPE=Release \
  -DQUORUMKIT_BUILD_BENCHMARKS=ON -DQUORUMKIT_BUILD_BRAFT_COMPAT=ON
cmake --build build-perf --target raft_disk --parallel 4
./build-perf/benchmarks/raft_disk --benchmark_filter=CorrectFiles \
  --benchmark_repetitions=7 --benchmark_enable_random_interleaving=true
```

The front desk is the only voter. It writes the opening barrier before
starting the clock. Each run sends 16 bursts of one or 32 corrections.
Each command takes 64 bytes. All writes fit in the first segment. The
voter uses the braft disk format. There are no network calls. The virtual
clock stays at 1,000 ms.

The first argument gives the burst size. The second chooses how to
submit it. With `0`, pass each correction to `Submit`. With `1`, pass
the waiting queue to `SubmitBatch`. Each call syncs the segment once.
The driver checks every caller's term before writing and reports the
positions in order after the sync.

Time covers one burst through the last return from the driver. CPU
covers the same loop. `items_per_second` counts applied corrections.
The latency counters give the 50th, 95th and 99th percentiles in
microseconds from arrival to application. All corrections in a burst
arrive together. Alice waits behind every earlier write in the queue.

On the same M3 with APFS, 118 of 121 samples in the submission loop
landed in the segment's `F_FULLFSYNC` call. Here are the medians from
seven runs in shuffled order. The range covers elapsed time per burst.
The last three columns measure one correction. All times are in ms.

| Corrections | Calls | Elapsed | CPU | p50 | p95 | p99 |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | 1 `Submit` | 4.05 (4.00 to 4.50) | 0.31 | 4.07 | 4.57 | 4.57 |
| 1 | 1 `SubmitBatch` | 4.06 (4.00 to 4.59) | 0.30 | 4.08 | 4.71 | 4.71 |
| 32 | 32 `Submit` | 132.69 (129.50 to 134.99) | 10.23 | 67.98 | 127.95 | 136.67 |
| 32 | 1 `SubmitBatch` | 5.35 (5.17 to 5.92) | 1.40 | 4.85 | 6.24 | 6.62 |

One save raised throughput from 241 to 5,980 corrections per second for
the full queue. The first caller has to wait for every write in its
batch to reach disk. Send a lone correction right away. A segment roll
can require more syncs. [Cut power during a roll](../compat/braft/tests/sync_recovery.cpp)
to see how much of the batch comes back. A failed save can leave a
prefix on disk. Check each request ID before retrying.

### How long does a correction take on three live voters?

Give the front desk and two offices their own brpc listeners on loopback
and their own log directories on the same disk. The [caller](raft_live/trial.cpp)
starts each run with a new group. One edit saves Dave on all three voters
and warms the connections. Start timing after that edit.

Build [stock braft and brpc](../.github/workflows/braft.yml) first. Set
`STOCK_PREFIX` to the installation prefix. The three programs use the
same command stream. Run each sample in a new process.

```sh
export PKG_CONFIG_PATH="$STOCK_PREFIX/lib/pkgconfig"
export LD_LIBRARY_PATH="$STOCK_PREFIX/lib"
cmake -S . -B build-live -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH="$STOCK_PREFIX" -DQUORUMKIT_BUILD_BRAFT_COMPAT=ON \
  -DQUORUMKIT_BUILD_BRPC=ON -DQUORUMKIT_BUILD_BRAFT_CPP_SHIM=ON \
  -DQUORUMKIT_BUILD_BRAFT_INTEROP_TESTS=ON
cmake --build build-live --parallel 4 --target raft_live raft_shim raft_stock
for host in raft_live raft_shim raft_stock; do
  ./build-live/benchmarks/"$host" 3 64 4 2 0
done
./build-live/benchmarks/raft_live 3 64 4 2 0 --batch
```

The arguments give the voter count (1, 3 or 5), bytes per command
(32 to 65,536), calls per burst (a divisor of 64), read interval in
calls and burst interval in ms. Here Alice queues four calls at once.
Every second call reads the last edit number through the log. Zero in
the fourth column means all writes. Zero in the last column starts the
next burst as soon as the front desk applies the previous one. A positive
interval sets the arrival times before the run. Late bursts wait in line.

The [driver](raft_live/driver.cpp) normally posts each call to `LiveReplica`.
With `--batch` it posts the whole burst and calls `SubmitBatch` once.
Every call still gets its own position and save callback. A lone call
goes straight to `Submit` in both runs.

The [Node caller](raft_live/node.cpp) uses `Node::apply` with either the
shim or stock braft. Each uses a synchronous segment log and the same
file sync call (`fsync` on Linux and `F_FULLFSYNC` on macOS). Stock braft
can group requests for a sync. Each read takes a log position. No run
uses a lease or a local read. All 64 calls fit in one open segment.

Latency runs from arrival to local application at the leader. Report the
50th, 95th and 99th percentiles in microseconds. `elapsed_us` ends at the
last reply. `cpu_us` covers all process threads through the caller waking
up. The driver also reports means per call for time to reach the worker,
time to the local save callback and time from there through replication,
commit and application. Check the position, bytes and last edit on every
voter. A refusal, an unexpected election or a ten-second wait for progress
fails the run. Keep timing out of the pass criteria.

Here are seven runs per case on an Apple M3 with APFS, Apple Clang 21
and Lean 4.36.0. The programs used Release builds with `-O3 -DNDEBUG`
and stock braft `8d0128e0` built with `-O2 -DNDEBUG`. Each round ran all
20 cases in shuffled order. All 140 runs finished with 64 replies and no
refusals or timeouts.

The table gives median elapsed time for 64 calls in ms. Parentheses show
the fastest and slowest runs. Use the five input columns as arguments.

| Voters | Bytes | Burst | Read every | Interval (ms) | Driver | Driver `--batch` | Node shim | Stock braft |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | 64 | 8 | 0 | 0 | 289 (273–293) | 38 (36–40) | 283 (271–287) | 64 (64–64) |
| 3 | 64 | 1 | 0 | 0 | 734 (680–763) | 692 (669–1057) | 709 (694–750) | 692 (637–720) |
| 3 | 64 | 4 | 2 | 0 | 1260 (1243–1277) | 180 (172–227) | 1240 (1233–1293) | 219 (174–241) |
| 5 | 4096 | 8 | 2 | 0 | 868 (858–879) | 158 (152–569) | 859 (829–895) | 195 (177–230) |
| 3 | 64 | 8 | 0 | 125 | 972 (967–979) | 889 (886–890) | 975 (971–981) | 889 (883–919) |

For the four-call burst above, each column below gives the median of
seven samples. Each run has only 64 calls, so p99 is the slowest call.

| Host | Calls/s | Process CPU (ms) | p50 (ms) | p95 (ms) | p99 (ms) |
| --- | ---: | ---: | ---: | ---: | ---: |
| Driver | 51 | 102 | 78.2 | 82.3 | 84.2 |
| Driver `--batch` | 355 | 43 | 10.5 | 13.2 | 13.3 |
| Node shim | 52 | 104 | 77.0 | 81.1 | 83.1 |
| Stock braft | 292 | 39 | 12.7 | 18.3 | 18.8 |

Posting the four calls together cut the mean wait for the driver worker
from 9.03 to 0.02 ms in the median run for that metric. The local save
cost 5.79 and 5.54 ms per caller. The time from save to application fell
from 50.95 to 5.67 ms. A batch changes both worker scheduling and the
number of writes per sync. The [disk run](#how-long-does-alice-wait-for-the-last-correction)
measures the cost of sharing the sync on one voter. The live runs show
overlapping ranges for a lone call and for several comparisons with
stock braft.

### How long does a quiet district wait?

The [districts](raft_live/groups.cpp) share one front desk and two branch
offices. Each office runs a brpc listener with a pool of workers. Each
district has its own three-voter group. They all use the same three
peer IDs. A correction names the district and the call number so a voter
can catch a request sent to the wrong group.

Use the live build above. Run one process per sample.

```sh
cmake --build build-live --target raft_groups
./build-live/benchmarks/raft_groups 8 2 total 25
./build-live/benchmarks/raft_groups 8 2 each 25
./build-live/benchmarks/raft_groups 8 2 hot 25
./build-live/benchmarks/raft_groups 8 2 each 25 --append-workers 4
./build-live/benchmarks/raft_groups 8 2 each 25 --spread --append-workers 4
```

The first two numbers give the district count and workers per office
(1 to 32 each). Each voter can queue 64 requests. After all three copies
of every file show Dave, the leaders take calls at 32 scheduled times.
The fourth argument sets the interval in ms (1 to 1,000). At 25 ms:

* `total` sends 40 calls/s across the districts in turn.
* `each` sends 40 calls/s to every district.
* `hot` sends the 17th call to the last district and the other 31 to
  district 0. Check how long the one caller in district 7 waits.

The front desk normally leads every district (`leaders=first`). With
`--spread`, districts 0, 1 and 2 elect the front desk, north office and
south office respectively. District 3 starts the cycle again. Each office
opens the groups in the same order so the same workers still handle each
voter. Look for `leaders=spread` in the header.

By default each follower saves entries on its replica worker. Add
`--append-workers N` to give each office 1 to 32 threads for follower
writes. The office assigns voters to these threads in opening order
and starts over at the first thread when it reaches the end. The leader
still saves each proposal on its replica worker. The header reports
`append_workers=0` for the default.

`elapsed_ms` includes all 32 intervals and the time to apply any remaining
writes on every voter. `peak_kib` is the process high-water mark for
resident memory. `growth_kib_per_group` divides the increase since listener
startup by the group count. That includes the first connections and shared
buffers. Compare fresh processes on the same OS.

Read one line per district. The counters start after warm-up.

* `peak_queue` counts calls posted to the leader that have yet to
  reach a worker. `max_wait_us` and `max_reply_us` run from scheduled
  arrival to the worker and to application on the leader, respectively.
* `events` counts worker reports across the three voters, including RPCs,
  timers and local calls. `wakeups` counts timer callbacks on the replica
  workers. `max_late_ms` measures the longest wait from a scheduled wakeup
  to the worker starting it.
* `appends` counts `AppendEntries` requests at the two follower listeners,
  including empty heartbeats. `max_gap_us` is the longest silence at
  either follower within the measurement window.
* The leader sends a heartbeat after 50 ms of inactivity. A follower
  starts a pre-vote after five seconds of silence. `election_timeouts`
  counts new pre-vote rounds. A new leader or a failed write ends the run.

Here are medians from seven runs per case on an M3 with APFS, Apple
Clang 21, Lean 4.36.0 and `-O3 -DNDEBUG`. Each run used a fresh process.
We shuffled the cases in each round, starting with seed 1042. The interval
was 25 ms. For each run, take the largest wait, timer delay and queue
depth across the groups. Count timer wakeups per group across all three
offices. No voter started a pre-vote during measurement.

| Groups | Workers per office | Calls | Growth (KiB/group) | Wakeups/group | Peak queue | Timer delay (ms) | Wait (ms) |
| ---: | ---: | --- | ---: | ---: | ---: | ---: | ---: |
| 1 | 2 | total | 9,280 | 26.0 | 1 | 4 | 5.2 |
| 4 | 2 | total | 2,588 | 17.8 | 1 | 6 | 6.6 |
| 8 | 2 | total | 1,340 | 17.9 | 1 | 5 | 6.4 |
| 4 | 2 | each | 2,656 | 18.5 | 3 | 57 | 57.7 |
| 8 | 2 | each | 1,392 | 8.6 | 14 | 440 | 461.3 |
| 8 | 4 | each | 1,558 | 11.0 | 10 | 300 | 314.4 |
| 8 | 2 | hot | 1,352 | 17.6 | 1 | 5 | 5.3 |

In the last row, the one caller in district 7 waited 5.0 ms for the
worker and 15.0 ms for the reply (12.6 to 56.7 ms). At 40 calls/s in
each of eight districts, moving from two workers to four cut the longest
wait from 428–508 ms to 271–349 ms. A worker stuck in a save also runs
fewer timers. Check timer delay alongside the wakeup count.

### Which worker waits for the disk?

Run eight districts on two replica workers per office. Each district
gets 32 calls at 25 ms intervals. The table shows the median of seven
runs on the same machine. Each cell measures the longest delay across
all eight groups. The reply column also gives the range over the runs.

| Leaders | Append workers per office | Worker wait (ms) | Timer delay (ms) | Gap between appends (ms) | Reply (ms) |
| --- | ---: | ---: | ---: | ---: | ---: |
| First | 0 | 449 | 421 | 496 | 954 (917 to 979) |
| First | 4 | 448 | 427 | 469 | 970 (925 to 995) |
| First | 8 | 462 | 439 | 490 | 983 (945 to 1,028) |
| Spread | 0 | 350 | 311 | 428 | 795 (781 to 897) |
| Spread | 4 | 304 | 295 | 598 | 755 (590 to 888) |
| Spread | 8 | 332 | 306 | 584 | 806 (692 to 894) |

Spreading leaders cut the longest worker wait in every run with inline
saves. The extra storage threads showed no clear gain in reply time.
With spread leaders, the longest silence at a follower ranged from 415
to 484 ms with inline saves. Four storage threads raised that range to
516 to 650 ms. No follower started a pre-vote.

Repeat with `hot` and spread leaders. The last district took 13 to 20 ms
to answer its one call in both cases. Keep saves inline unless another
group's disk work holds up this worker.

### Why did the leader step down?

The first office checks for recent quorum contact after 1,000 ms and
then every 50 ms. It counts from the time it queued each request that
got a matching reply. The five-second follower timeout controls when
a follower starts a pre-vote. A busy leader can step down first. See
[`DelayedQuorumCheck`](../tests/cpp/raft/driver_smoke.cpp) for the
one-millisecond boundary.

Try running these two processes together. Each starts three listeners
and opens its own stores. They share the CPU and disk.

```sh
./build-live/benchmarks/raft_groups 8 1 each 25 &
inline=$!
./build-live/benchmarks/raft_groups 8 2 each 25 --append-workers 8 &
queued=$!
wait "$inline" || echo 'Inline run failed'
wait "$queued" || echo 'Worker run failed'
```

On the M3, both programs lost leadership in all eight paired runs.
We recorded the request ages at the failed quorum check. In district 3
one check ran 714 ms late. The latest requests with replies from the
two followers were 1,173 and 1,129 ms old. Neither counted. A timer
delay below 1,000 ms can still leave a voter without a quorum.

Keep the failed runs with the workload. A separate series of 91 single
processes lost five leaders, all in `each` mode with eight districts.
Another 91 with the age recorder finished. Load and scheduling vary.
The tables above describe completed runs. They give no guarantee that
the worker can keep up at that rate.

### Can Alice write while another district saves a snapshot?

Add a [second group](raft_live/neighbor.cpp) at the front desk. It has
one voter. With one worker, both leaders run on the same thread. With
two, each has its own thread. The groups share a listener and disk.

```sh
for workers in 1 2; do
  for fault in snapshot apply queue disk; do
    ./build-live/benchmarks/raft_groups 1 "$workers" total 25 "$fault"
  done
done
```

`neighbor` names the fault. Pause the second group while it writes a
snapshot, applies a correction or holds a full queue. Release it when
the ninth call is due, 200 ms into the run. The queue holds eight calls.
Check that it refuses the ninth and drains all eight. For `disk`, move
the open segment out of the way and wait for the write to fail before
starting the clock. The neighbor stays stopped. The memory figure counts
both groups. The timing line covers Alice’s three voters alone.

These are the medians of the longest delays in the same seven rounds.
The wait column includes the range. All times are in ms.

| Neighbor | Workers | Wait | Reply | Gap between appends | Timer delay |
| --- | ---: | ---: | ---: | ---: | ---: |
| Snapshot | 1 | 222 (215–225) | 269 | 228 | 214 |
| Snapshot | 2 | 5 (5–5) | 17 | 46 | 4 |
| Apply | 1 | 204 (201–205) | 249 | 210 | 203 |
| Apply | 2 | 5 (5–12) | 17 | 47 | 5 |
| Full queue | 1 | 205 (202–205) | 249 | 211 | 198 |
| Full queue | 2 | 5 (5–5) | 16 | 46 | 5 |
| Missing segment | 1 | 5 (5–11) | 17 | 47 | 5 |
| Missing segment | 2 | 5 (5–7) | 19 | 47 | 4 |

In one profile, 190 samples on the replica worker landed in
`SaveSnapshot`. The pause held up Alice's writes and heartbeats on
that same worker. `frozen` gives the snapshot worker the same file and
pause. Run both paths with one replica worker:

```sh
./build-live/benchmarks/raft_groups 1 1 total 25 snapshot
./build-live/benchmarks/raft_groups 1 1 total 25 frozen
```

In seven more shuffled rounds on the same machine, the longest reply
time fell from 269 ms (266–274) to 17 ms (15–19). The longest gap at a
follower fell from 228 ms to 46 ms. The queue peaked at one call in all
seven `frozen` runs. With two replica workers, both paths took 16–19 ms
for the slowest reply. All 28 runs checked the snapshot index and name
on disk. This measures a slow writer with a small image. The application
still pays to freeze its state. Publication and trimming the log still
run on the replica worker.

### Can a follower's disk stop the leader of another group?

Put a [follower](raft_live/follower.cpp) on the front desk's worker.
Its leader sends Shirley at index 1 in term 5. Pause the follower just
before it saves the new term. Alice now sends 32 corrections to her
own district. Release the follower when her ninth call is due.

```sh
./build-live/benchmarks/raft_groups 1 1 total 25 append
./build-live/benchmarks/raft_groups 1 1 total 25 append --append-workers 1
```

The follower has to save the term, write the entry, apply Shirley once
and acknowledge the write. The program reopens the term file and log
after shutdown. All 28 runs passed these checks. Each row gives the
median of seven runs on the same machine. The reply column includes
the range of the longest reply time in each run.

| Replica workers | Append workers | Peak queue | Timer delay (ms) | Gap between appends (ms) | Reply (ms) |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | 0 | 9 | 187 | 221 | 261 (256 to 271) |
| 1 | 1 | 1 | 6 | 49 | 27 (19 to 166) |
| 2 | 0 | 1 | 7 | 51 | 21 (19 to 45) |
| 2 | 1 | 1 | 8 | 50 | 21 (19 to 166) |

One storage thread let the shared worker serve Alice during the pause.
With two replica workers the groups already ran on separate threads.
Groups assigned to the same storage thread still wait for one another.

### When can Alice write again after a restart?

Run the same disk program with a log full of corrections. The two
arguments give the number of saved commands and the bytes per command.

```sh
./build-perf/benchmarks/raft_disk --benchmark_filter='IndexLog|FirstCorrection' \
  --benchmark_repetitions=7 --benchmark_min_time=0.15s \
  --benchmark_enable_random_interleaving=true
```

`IndexLog` opens and closes the same log with a warm page cache. Each
open checks every header and payload, indexes the terms and syncs the
open segment and its directory. `scan_bytes` counts the encoded bytes
in the segment. Each record has a 24-byte header. The count excludes
metadata files and filesystem read-ahead.

`FirstCorrection` starts each repetition with a fresh copy of the same
history. The clock starts when the front desk opens its store. `open_us`
includes the scan and voter recovery. Advance virtual time by 1,000 ms
to elect the only voter. `elect_replay_us` covers saving the vote and
opening barrier and applying the old commands. `replay_bytes` counts
the encoded records read again for application. Both durations are in
microseconds. Elapsed time ends when the driver returns the position of
Alice's new correction after applying it.

With 32,768 short commands, the scan spent most of its time in `pread`.
It used to read a header and a payload for every term. Reading in 64 KiB
windows cut the median `IndexLog` time from 27.1 ms (25.4 to 35.4) to
5.7 ms (4.9 to 9.5). The scan still checks all 2,883,584 bytes. It frees
the window before opening the next segment.

During replay, 812 samples in `ApplyCommitted` landed in `openat`.
The voter opened the same file for every record. Keep one descriptor
for consecutive reads. Check the file name against its device and inode
and verify the checksums on each read. Close it at the end of the segment
or before changing the log.

Here is the time to Alice's first reply in ms. Each cell gives the median
and range of seven runs on an M3 with APFS, Apple Clang 21, Lean 4.36.0
and Release flags `-O3 -DNDEBUG`. The middle column of times changes
only the scan. The last one also reuses the file.

| Commands | Bytes each | Original | Read ahead | Read ahead and reuse |
| ---: | ---: | ---: | ---: | ---: |
| 1,024 | 64 | 23.9 (22.8 to 25.9) | 23.9 (22.2 to 34.2) | 14.9 (13.9 to 19.1) |
| 32,768 | 64 | 382.7 (374.3 to 412.8) | 356.7 (349.7 to 413.5) | 72.1 (68.7 to 76.1) |
| 1,024 | 4,096 | 44.2 (42.2 to 48.1) | 42.9 (41.5 to 50.8) | 33.3 (32.0 to 39.0) |

For the long log, median CPU time fell from 367.6 ms to 58.4 ms. The
front desk read the same 2,883,584 bytes again for application. With
4 KiB commands, the ranges for the first two versions overlap. The
largest saving came from opening fewer files during replay.

### Which readers can share a quorum round?

The front desk has applied Alice's correction to file 1042. Now 64
readers ask how many corrections it has applied. The first 32 are
waiting when the front desk starts the round. The rest arrive before
the first reply. Can those replies cover the late arrivals?

```sh
./build-perf/benchmarks/quorumkit_benchmarks \
  --benchmark_filter=ReadBurst --benchmark_repetitions=7 --benchmark_min_time=0.08s
```

The arguments give the voter count and maximum readers per round.
Freeze the first batch before calling `BeginReadQuorum`. After delivery,
`CheckReadQuorum` checks the term, membership and application position.
Answer that batch before handling another driver event. Start a fresh
round for everyone still waiting. Each caller should get 1.

Here are the elapsed times for all 64 calls on the same M3. The table
shows the median and range across seven runs. Every round sends one
request to each follower. The voters use memory and replies arrive in
send order with zero network delay.

| Voters | Readers per round | Rounds | Requests | Time in µs |
| ---: | ---: | ---: | ---: | ---: |
| 3 | 1 | 64 | 128 | 117 (117 to 120) |
| 3 | 32 | 2 | 4 | 3.97 (3.93 to 4.09) |
| 5 | 1 | 64 | 256 | 257 (256 to 264) |
| 5 | 32 | 2 | 8 | 8.45 (8.35 to 8.59) |

[Delay one reply](../tests/cpp/raft/driver_reads_smoke.cpp) in
`SeparateReadRounds`. The archive's first reply reaches the front desk
during Dave's round. It comes from a request sent before Dave asked.
Dave has to wait. The archive takes over before the next reply, so the
front desk can no longer answer him.

## Which group has the file?

Alice has 65,536 files to check at the National Goose Registry. How much
longer does it take to find each owner when the map grows from 16 rows
to 65,536? Run the same lookups through all five language APIs.

Use the Release build above. Run the commands from the checkout root.
To run all five, install Rust 1.85 or newer, [uv](https://docs.astral.sh/uv/getting-started/installation/)
with Python 3.11 or newer, JDK 25 and the [Java build tools](../website/docs/java/first-order.md#open-for-business).

```sh
cmake --build build-perf --parallel 4
cmake --install build-perf --prefix "$PWD/build-perf/sdk"
export LIBRARY_PATH="$PWD/build-perf/sdk/lib"
if [ "$(uname)" = Darwin ]; then
  export DYLD_LIBRARY_PATH="$LIBRARY_PATH"
  export QUORUMKIT_NATIVE="$LIBRARY_PATH/libquorumkit_native.dylib"
else
  export LD_LIBRARY_PATH="$LIBRARY_PATH"
  export QUORUMKIT_NATIVE="$LIBRARY_PATH/libquorumkit_native.so"
fi

./build-perf/benchmarks/quorumkit_benchmarks --benchmark_filter=RingLookup \
  --benchmark_min_time=0.1s --benchmark_repetitions=5
cargo bench --manifest-path api/rust/Cargo.toml --bench lookup
(cd api/java && ./gradlew shadowJar)
java --enable-native-access=ALL-UNNAMED -Djava.library.path="$LIBRARY_PATH" \
  -cp api/java/build/libs/quorumkit-all.jar benchmarks/Lookup.java
uv run --locked python api/python/examples/lookup_cost.py
```

Each program builds a complete map with 16, 256 and 65,536 rows. Row
zero belongs to group 1. The high 16 bits of each key give its slot.
Start at slot zero and advance by 40,503 modulo 65,536. The stride is odd,
so each pass visits every slot once. With 256 rows, slots 0 through 255
belong to group 1 and slot 256 belongs to group 2.

Compare the middle of five wall clock samples in nanoseconds per lookup.
Each lookup checks the group ID against the slot number. The clock skips
map creation and key generation. Google Benchmark times whole passes in
[C and C++](sharding.cpp). [Rust](../api/rust/benches/lookup.rs) and
[Python](../api/python/examples/lookup_cost.py) skip two warmup passes.
[Java](Lookup.java) skips 100 to give the JVM time to compile the loop.
Timing includes the cost of returning a row to the caller. C and Rust
borrow a row. C++, Java and Python return a copy.

## What does the line at the sign cost?

Five boards list *Gale* for inspection. The last door, E, wants to
read the notice or post a 64-byte name. Give E the only call. Now let
four other writers line up first. Does E send more packets?

```sh
./build-perf/benchmarks/quorumkit_benchmarks --benchmark_filter=Abd
```

[`abd.cpp`](abd.cpp) starts one or five calls at tick zero in door order.
A packet takes one tick to arrive. Each door handles one packet per tick
in arrival order. The local copy counts toward the majority. A save
finishes in the same tick. `AbdSingleWrite` gives E the only paintbrush.
The other cases let every peer write.

| E's call | Callers | Packets | Wire bytes | Saves | Image bytes | Completion tick | Timeouts |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Read | 1 | 16 | 1,504 | 1 | 117 | 7 | 0 |
| Read | 5 | 16 | 1,504 | 1 | 117 | 14 | 0 |
| Single writer | 1 | 8 | 1,056 | 5 | 885 | 3 | 0 |
| Write | 1 | 16 | 1,744 | 6 | 1,002 | 7 | 0 |
| Write | 5 | 16 | 1,744 | 6 | 1,002 | 14 | 0 |
| Isolated write | 1 | 12 | 888 | 1 | 117 | | 1 |

The wait doubles. The packet count stays the same. All queries reach
the doors before any new name does. E sees Gale on a read. On a write,
E wins the tie at counter one. The sole writer saves its request number
with the new tag and name. A writer that queries first pays for a
separate save. Even a read spends a durable request number.

The counters charge E for its own call, including late replies and
remote saves. `completion_ticks` stops at E's receipt. `AbdTimeout`
drops every query, retries at ticks 4 and 8 and times out at 12. It
records one timeout and leaves out the completion time.

The wall clock measures the whole round, including other writers and
late deliveries. It starts after opening five fresh peers and stops
when the queues drain. The disks count image writes in memory. Actual
sync time and network latency depend on the host.

### What does a lost acknowledgment cost?

`AbdRecover` opens three copies of one register in memory. B starts a
read. A saves a write and answers B's query. A loses power before either
neighbor gets the write. B copies the new value to C. C saves it and
loses the acknowledgment.
B retries, finishes the read, restarts and reads through C again.

```sh
./build-perf/benchmarks/quorumkit_benchmarks \
  --benchmark_filter='^AbdRecover' --benchmark_min_time=0.12s \
  --benchmark_repetitions=9
```

The argument counts bytes in A's write. Each round sends 17 packets and
saves eight images, including the three initial images. Ten packets and
four images carry the new value. At 64 KiB that adds up to 656,914 bytes
on the wire and 263,064 bytes written to the stores. B retries with the
same bytes. C's generation stays at 2. B uses request 1 before restart
and request 2 afterwards. Both reads must return A's bytes at tag `(1, 0)`.

On short writes we spent time reversing lists for each integer in the
headers. [Build the list from the low byte up](../lean/QuorumKit/Foundation/BigEndian.lean)
and each byte enters the list once. At 64 KiB, 799 of 875 samples in the
original recovery round landed in the checksum loop. Passing both sums
to the next iteration saves a reference count check on every byte.
[checksum_eq](../lean/QuorumKit/ABD/History/Records.lean) compares that
scan with the original loop for every input.

Here are nine runs on an Apple M3 with macOS 27.3.1, Apple Clang 21,
Lean 4.36.0 and a Release build. Each pair ran in fresh processes in
random order. Times are median CPU µs per round with the range in
parentheses. The packet, byte and save counts matched in every run.

| Change | Value bytes | Before | After |
| --- | ---: | ---: | ---: |
| Build each field once | 64 | 86.4 (85.6 to 88.2) | 61.9 (61.6 to 64.5) |
| Build each field once | 4,096 | 228 (227 to 229) | 203 (200 to 208) |
| Pass the two sums directly | 4,096 | 203 (195 to 208) | 106 (104 to 107) |
| Pass the two sums directly | 65,536 | 2,220 (2,215 to 2,412) | 860 (850 to 879) |
| Append the value once | 65,536 | 873 (859 to 887) | 840 (825 to 857) |

The last change writes the tag and length straight into the packet or
image. That saves two copies of the value. At 64 KiB the new encoder
won all nine pairs by 27 to 40 µs. We ran another 19 pairs with
`--benchmark_min_time=0.45s`. CPU time varied from 817 to 1,163 µs
before the change and 788 to 1,127 µs after it. The new encoder won
every pair. The median saving was 38 µs. At 64 bytes both encoders
took about 56 µs.

## How long does A suspect a working printer?

A pings B four times. Drop B's third reply. A waits 3 ms, finds no
helpers and suspects B at 10 ms. A puts that report on the next ping.
B answers with a newer incarnation two milliseconds later. Now stop C
just before A's fifth ping. A suspects C in 10 ms and marks it dead
after another 20 ms. All times here use the host's virtual clock.

Run from the repository root with Google Benchmark installed:

```sh
cmake -S . -B build-perf -DCMAKE_BUILD_TYPE=Release \
  -DQUORUMKIT_BUILD_BENCHMARKS=ON -DQUORUMKIT_BUILD_SWIM=ON
cmake --build build-perf --target quorumkit_benchmarks --parallel 4
./build-perf/benchmarks/quorumkit_benchmarks \
  --benchmark_filter='^SwimProbe' --benchmark_min_time=0.15s
```

The first number counts remote peers per detector. The second counts
other peers that announce a new incarnation each round. C also returns
at the start of each round. A packet has room for eight reports. Each
report travels once per sender. Count the lost reply too. After two
warm-up rounds the five probes send nine packets. A wakes five times
for timers and suspects one live peer. Discovery, gossip, delivery and
checks all run on the same thread.

The profile showed A pairing every old row with its replacement. At
512 peers that step took 325 samples in the quiet case. [Compare each
row as it changes](../lean/QuorumKit/SWIM/Detector.lean) and the driver
can skip building the list of pairs. `refresh_eq` proves that both the
roster and the list of changes keep their original order.

Here are median CPU times in µs for the five probes, with the range of
nine pairs of runs on an Apple M3, macOS 27.3.1, Apple Clang 21 and
Lean 4.36.0. Each pair ran in fresh processes in random order. All
packet sizes, timer counts and detection times matched.

| Peers | Other updates | Bytes per probe | Before | After |
| ---: | ---: | ---: | ---: | ---: |
| 4 | 0 | 116 | 43.0 (42.6 to 43.1) | 41.7 (41.0 to 42.0) |
| 4 | 2 | 129.6 | 49.9 (49.3 to 50.3) | 48.3 (47.9 to 49.1) |
| 64 | 0 | 116 | 84.0 (83.6 to 85.4) | 65.1 (64.7 to 65.8) |
| 64 | 16 | 224.8 | 194 (193 to 195) | 158 (157 to 158) |
| 512 | 0 | 116 | 428 (425 to 430) | 240 (238 to 241) |
| 512 | 16 | 224.8 | 897 (890 to 920) | 543 (539 to 548) |

## Which peer has the winning vote?

`PaxosSelect` asks every acceptor for a promise. The first peer reports
its vote at ballot 5, the next at 4 and so on. Which peer has the command
the new leader needs? Peer zero. Try 3, 5 and 64 replies. Each iteration
times the C call that checks the replies and selects one source for a
single slot. The host already has the command bytes.

## How often does a fast round save a trip?

Alice proposes *Steve* for the cover. Bob proposes *Shirley*. The
benchmark gives each caption 64 bytes, all `A` for Alice or all `B`
for Bob. Suppose the front desk, B, hears Bob first and the other
four hear Alice first. Can Steve still win in two hops? Unplug E and
try again. [Run both drawings](paxos_drawing.cpp):

```sh
./build-perf/benchmarks/quorumkit_benchmarks \
  --benchmark_filter='Paxos(Fast|Classic)' --benchmark_min_time=0.05s \
  --benchmark_repetitions=5 --benchmark_report_aggregates_only=true \
  --benchmark_out=drawings.json --benchmark_out_format=json
```

Start with five fresh voters and one slot. A prepares with three
promises. Finish the prepare and deliver any invitations before timing.
At tick zero send the proposals. Each hop takes one tick. Process ties in
send order. Charge no virtual time for saves or computation. Stop the
virtual clock when A learns the decision. Drain the rest of the packets
and check that every live desk learns the same name exactly once.

- **PaxosClassic** sends one copy of each proposal to A. A gives the slot
  to the first arrival. Three votes decide it. A learns at tick three.
- **PaxosFast** sends one copy to each voter. Each saves the first proposal
  and sends its vote to all four neighbors. Four matching votes let A
  finish at tick two. A split can still give one caption four votes.
- If A has no answer at tick four, start a fresh classic prepare. ABC
  answer first. Allow two hops for promises and two more for votes.
  A learns at tick eight. Count one recovery attempt for that drawing.

Only Alice enters `Solo`. In `Race`, try all 32 ways the two applicants
can divide the five first votes. Repeat each arrival sequence in
`Offline` with E unplugged after setup. In `Occasional`, Bob enters
every 32nd drawing. Run all 32 races among 992 solo drawings. `Lost`
starts like `Solo` and drops every vote report to A until recovery.

| Fast workload | Drawings | Split votes | A learns fast | Recovery attempts |
| --- | ---: | ---: | ---: | ---: |
| Solo | 1 | 0 | 1 | 0 |
| Occasional | 1,024 | 30 | 1,004 | 20 |
| Race | 32 | 30 | 12 | 20 |
| Offline | 32 | 28 | 4 | 28 |
| Lost | 1 | 0 | 0 | 1 |

Classic needed recovery only in `Lost`. The JSON gives the rates per
drawing as `split_rate`, `fast_rate` and `recovery_rate`. These are
frequencies in this workload. Use your own arrival data to predict a rate.

Here are medians of five Release runs on Apple silicon. Each row shows
mean work per drawing and two latency percentiles. Count every peer
packet sent, even one we drop. Peak counts queued packets after drops.
Count client traffic separately at 64 bytes per copy (`client_copies`)
plus any framing the host adds. No reply to the applicant is timed.

| Drawing | Packets | Peak | Wire bytes | Saves | Disk bytes | Tick p50 | Tick p99 | µs p50 | µs p99 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Fast Solo | 20 | 20 | 2,140 | 5 | 590 | 2 | 2 | 25.42 | 46.38 |
| Classic Solo | 16 | 6 | 1,624 | 5 | 880 | 3 | 3 | 8.42 | 8.79 |
| Fast Occasional | 20.63 | 20 | 2,202.19 | 5.20 | 613.05 | 2 | 8 | 24.88 | 65.50 |
| Classic Occasional | 16 | 6 | 1,624 | 5 | 880 | 3 | 3 | 8.21 | 8.83 |
| Fast Race | 40 | 20 | 4,130 | 11.25 | 1,327.5 | 8 | 8 | 65.75 | 69.13 |
| Classic Race | 16 | 6 | 1,624 | 5 | 880 | 3 | 3 | 8.25 | 9.21 |
| Fast Offline | 39.63 | 12 | 4,022.88 | 11 | 1,298 | 8 | 8 | 45.17 | 50.38 |
| Classic Offline | 14 | 4 | 1,490 | 4 | 704 | 3 | 3 | 6.83 | 7.21 |
| Fast Lost | 52 | 20 | 5,324 | 15 | 1,770 | 8 | 8 | 59.50 | 65.29 |
| Classic Lost | 32 | 6 | 3,264 | 15 | 2,255 | 8 | 8 | 19.21 | 21.38 |

The occasional race moves the fast drawing's 99th percentile from two
ticks to eight. Even alone, Alice needs 20 peer packets. The wall
clock includes all the work through the last delivery and the checks,
on one thread with memory stores. The JSON gives those times in
nanoseconds. Actual network and disk delays depend on the host.

## What does one missing reply cost?

A sends 64-byte commands to B. B votes for every command. Drop the last
acknowledgment. Keep C offline. Try the four cases in
[`paxos_log.cpp`](paxos_log.cpp) with `--benchmark_filter=Paxos`.

- **`PaxosRetry`** times one call at A. Count the packets and their bytes.
- **`PaxosIdle`** calls `Retry()` at B, which has no proposals to send.
- **`PaxosDuplicate`** delivers the last accept again at B. Count the
  bytes B writes to disk and the size of its reply.
- **`PaxosTakeover`** brings C up empty. Start the clock at `Prepare()`.
  Stop when C has processed B's promise and saved its own votes. Count
  bytes written by both peers and all packets through C's first accepts.

The disks hold journal records in memory. Times include encoding. The
host pays for delivery and sync separately. The raw JSON records
`packets`, `wire_bytes` and `disk_bytes` for the calls that count them.
These are the medians of five Release runs on Apple silicon with
`--benchmark_min_time=0.05s`.

| Commands | A retry | Retry bytes | B duplicate | Disk bytes | C takeover | Disk bytes | Wire bytes |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 8 | 1.65 µs | 2,176 | 192 ns | 0 | 12.3 µs | 913 | 3,037 |
| 256 | 55.1 µs | 69,632 | 199 ns | 0 | 331 µs | 20,009 | 91,573 |
| 1,024 | 57.7 µs | 69,632 | 200 ns | 0 | 1,180 µs | 79,145 | 156,853 |

A sends up to 256 slots to two peers per call. B can answer a repeat
with 67 bytes from the earlier vote. Its idle retry took about 4 ns at
both lengths tested.

## How big is the gap?

Let C hear about the whole log except for a run of decisions in the
middle. B reports every decision. Time a complete pass over the slots
still missing at C, including every call while `Step.more` is true.
The first number is the log length. The second is the size of the gap.

```sh
./build-perf/benchmarks/quorumkit_benchmarks \
  --benchmark_filter=PaxosMissing --benchmark_min_time=0.05s \
  --benchmark_repetitions=5 --benchmark_report_aggregates_only=true
```

Here are median wall times from five Release runs on Apple silicon.
The leader sends one 136-byte decision per missing slot. A pass with
no work takes one call to find out that the retry map is empty.

| Commands | Missing | Calls | Packets | Bytes | Time |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 8 | 1 | 1 | 1 | 136 | 229 ns |
| 1,024 | 0 | 1 | 0 | 0 | 4.27 ns |
| 1,024 | 1 | 1 | 1 | 136 | 227 ns |
| 1,024 | 3 | 1 | 3 | 408 | 705 ns |
| 1,024 | 257 | 2 | 257 | 34,952 | 62.0 µs |

Each batch stops at 256 slots or 1 MiB of encoded packets. The byte
limit matters when a large group misses the same decisions. Each decision
also costs a reply on first delivery. In this example C sends 67 bytes
per decision it hears about. The table counts only A's retry traffic.

### Where did the retry spend its time?

C missed slots 384 through 640 in a log of 1,024 commands. A already
knows which slots to send. It walks the missing slots in order and
encodes 257 decisions in two calls. After timing the retry we compare
each packet with the decision C missed. We deliver the packets and
acknowledgments. C must reach slot 1,024 and A's next retry must send
nothing. A makes no new disk writes.

The profile led to `std::string::push_back`. A wrote each ballot and
slot number one byte at a time. [The writer](../api/cpp/src/bytes/record_io.hpp)
now fills a four or eight byte field on the stack and appends it once.
B uses the same code to answer a duplicate accept. C uses it to take
over the log.

```sh
./build-perf/benchmarks/quorumkit_benchmarks \
  --benchmark_filter='^Paxos(Missing|Duplicate|Retry|Takeover|Window|Publish)' \
  --benchmark_min_time=0.055s
```

We ran that command nine times per build on an Apple M3 with macOS
27.3.1, Apple Clang 21 and Lean 4.36.0. Each pair ran in random order
with Release builds. Here are median wall times and ranges in µs for
1,024 commands. Packet counts and byte counts matched for all 28 cases.

| Operation | Before | After |
| --- | ---: | ---: |
| Retry 256 slots to B and C | 56.02 (55.48 to 59.20) | 44.24 (43.52 to 44.51) |
| Fill one slot at C | 0.182 (0.179 to 0.188) | 0.133 (0.129 to 0.135) |
| Fill 257 slots at C | 49.66 (49.12 to 50.94) | 37.34 (37.07 to 38.07) |
| Answer a duplicate accept at B | 0.200 (0.199 to 0.210) | 0.155 (0.154 to 0.157) |
| Take over at C | 1,224 (1,204 to 1,243) | 1,139 (1,107 to 1,155) |

The 257-slot gap cost 193 ns per missing slot before the change and
145 ns afterwards. An empty retry took 4 ns in both builds. A takeover
with a 65,537-byte checkpoint and eight open slots took about 506 µs
in both builds.

## What did the checkpoint save?

Keep eight live commands. Put the checkpoint at slot 8, then at slot
1,024. Use the same 64-byte name both times. Which operation should
notice the extra thousand decisions?

```sh
./build-perf/benchmarks/quorumkit_benchmarks \
  --benchmark_filter='Paxos(Window|Publish)' --benchmark_min_time=0.05s \
  --benchmark_repetitions=5 --benchmark_report_aggregates_only=true
```

`PaxosWindowRetry`, `PaxosWindowIdle`, `PaxosWindowDuplicate` and
`PaxosWindowTakeover` run the four calls above. The two numbers after
each name give the cut and the size of the saved state in bytes. A and
B save their checkpoints before timing starts. C has an empty disk.
Count both directions of each checkpoint transfer and the votes C
writes before sending accepts. These are medians from five Release runs
on Apple silicon with the command above.

| Cut | State bytes | A retry | B idle | B duplicate | Disk bytes | C takeover | Disk bytes | Wire bytes |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 8 | 64 | 1.76 µs | 4.41 ns | 208 ns | 0 | 60.2 µs | 1,103 | 3,549 |
| 1,024 | 64 | 1.79 µs | 4.41 ns | 209 ns | 0 | 59.8 µs | 1,103 | 3,549 |
| 1,024 | 65,537 | 1.76 µs | 4.41 ns | 208 ns | 0 | 559 µs | 66,576 | 69,252 |

The extra decisions cost no bytes in these calls. A sends 16 packets and
2,336 bytes on every retry. Each copy of the saved state costs space
and time. Pad the name to 65,537 bytes. C now needs a second page for
the last byte. The takeover grows from 21 packets to 23.

`PaxosPublish` times `SaveCheckpoint` at one voter. Start with two
64-byte commands. Save the first name and keep the vote for the second.
The application has already encoded the name. With 64 bytes of state,
publication wrote 257 bytes in 1.16 µs. With 65,537 bytes it wrote
65,730 bytes in 287 µs. The store counts bytes in memory. Include the
cost of encoding receipts and syncing files when sizing a real till.

## Does a lost reply cost a second save?

B has Steve on disk. A sends the same accept again. B checks the
promise, slot, ballot and entry. The earlier save covers the reply.
A higher ballot needs another save even if the name stays the same.

Run the duplicate cases with `--benchmark_filter='Paxos(Window)?Duplicate'`.
These are median wall times from five Release runs on Apple silicon with
`--benchmark_min_time=0.05s`. Each retry wrote zero bytes.

| B's disk | Commands after the cut | Reply bytes | Time |
| --- | ---: | ---: | ---: |
| Full log | 8 | 67 | 192 ns |
| Full log | 256 | 67 | 199 ns |
| Full log | 1,024 | 67 | 200 ns |
| 64 bytes at slot 8 | 8 | 77 | 208 ns |
| 64 bytes at slot 1,024 | 8 | 77 | 209 ns |
| 65,537 bytes at slot 1,024 | 8 | 77 | 208 ns |

## How much does one promise write?

B has an 8 MiB checkpoint and eight later votes. A asks B to promise
ballot four. How many bytes of the till changed? None. B appends a
[105-byte promise](paxos_save.cpp). The [directory journal](../website/docs/paxos/power.md#which-file-should-b-trust)
also publishes a 67-byte record naming the last complete batch.

```sh
./build-perf/benchmarks/quorumkit_benchmarks \
  --benchmark_filter='Paxos((Named)?(Vote|Promise|Repeat|Replace)|Marker)' \
  --benchmark_repetitions=3
```

Read the three arguments as live votes, checkpoint slot and checkpoint
bytes. Zero for the slot selects the full log. Each command has 64 bytes.
Reopen the same disk before each new promise or vote. Time `Receive`
from the arrival of A's packet through the save and the construction of
B's reply. `saves` counts calls to the in-memory store and `disk_bytes`
counts the bytes passed to it. `reply_bytes` counts the encoded reply.
File sync and network delivery happen outside this experiment.

How much time did setup take? `reopen_ns` gives the mean time per
`Driver::Reopen`, including the copy from `Load`. `reopen_bytes` gives
the size of that copy. The benchmark builds the base before either
clock starts. Each run uses 100 calls. Calibrating on the vote alone
can spend hours reopening a large base.

These are the middle results of three Release runs on Apple silicon.
Each run reports the 50th and 99th of 100 calls sorted by elapsed time.
The raw `p50_ns` and `p99_ns` counters use nanoseconds.

| Call | Live votes | Checkpoint at slot 1,024 | Disk bytes | Reply bytes | p50 (µs) | p99 (µs) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Promise | 8 | None | 99 | 743 | 1.67 | 1.79 |
| Promise | 8 | 64 bytes | 105 | 781 | 1.67 | 1.75 |
| Promise | 8 | 8 MiB | 105 | 781 | 4.58 | 10.79 |
| Vote | 8 | None | 176 | 67 | 0.96 | 1.04 |
| Vote | 65,535 | None | 176 | 67 | 2.21 | 5.79 |
| Vote | 8 | 64 bytes | 182 | 77 | 1.04 | 1.13 |
| Vote | 8 | 8 MiB | 182 | 77 | 1.92 | 7.75 |
| Read marker | 8 | 8 MiB | 122 | 77 | 2.00 | 8.46 |

Each batch saves its ballot once. A vote adds 77 bytes: a slot, an
entry tag, a length and 64 bytes of payload. A marker adds 17 bytes.
Try `PaxosNamedPromise` and `PaxosNamedVote` to list the same majorities
by name. Encoding AB, AC and BC adds 43 bytes to each batch and reply.

Compare the [same experiment at `f328fe2`](https://github.com/bringhurst/quorumkit/tree/f328fe2/benchmarks#how-much-does-one-promise-write).
With 8 MiB of state the promise wrote 8,389,396 bytes and the vote
wrote 8,389,481. Reopening that base still reads 8,389,396 bytes.
Here the mean time to reopen for the vote was 33.9 ms.

## How many bytes cross the Java bridge?

B has saved eight commands above a checkpoint. A sends a ninth, repeats
it and starts a read. A then asks B for a fresh promise. How much does
Java copy if B's till grows from zero bytes to 8 MiB?

[Count the two buffers](../api/java/src/test/java/org/quorumkit/paxos/JournalBridgeTest.java)
in `NativeHandle.call` for `file`, three voters and format `name/1`.
Each row gives the same counts for both tills. The request goes from
Java to C++. Each reply includes B's status and one packet for A.

| Call | Request bytes | Reply with `Journal.directory` | Reply with `Journal.Storage` |
| --- | ---: | ---: | ---: |
| Vote for a 64-byte command | 146 | 173 | 379 |
| Repeat that vote | 146 | 173 | 173 |
| Vote for a read marker | 86 | 173 | 319 |
| Promise with nine votes and a marker | 69 | 987 | 1,116 |

The directory owner writes the files in C++. A Java store gets each
batch with 24 bytes for the cursor and length. The new command adds
182 + 24 bytes to the reply. A retry needs no save. Naming AB, AC and
BC adds 43 bytes per packet and another 43 per batch sent to Java.
Reopening a voter also copies the saved till into Java to restore the
application. These counts cover the four calls after open.

<a id="what-if-b-takes-over-with-the-same-orders"></a>

## What if B takes over with the same votes?

A loses B's reply for the last command. `PaxosRepeat` keeps B open and
resends that accept. Each retry reads the same vote. B sends the same
answer and writes zero bytes.

Now A goes offline. `PaxosReplace` reopens B before each takeover.
Start the clock at `Prepare`. B saves a promise for ballot two. Give B
an empty promise from C. B votes again for every command in one save.
Stop when B has built the first batch of accepts. Check all the votes
on disk, including any that B has yet to send.

| Call | Live votes | Checkpoint at slot 1,024 | Bytes read at open | Bytes written | p50 (µs) | p99 (µs) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Repeat | 8 | None | 782 | 0 | 0.208 | 0.250 |
| Repeat | 8 | 8 MiB | 8,389,396 | 0 | 0.209 | 0.375 |
| Replace | 8 | None | 782 | 814 | 11.42 | 12.42 |
| Replace | 8 | 8 MiB | 8,389,396 | 826 | 32.42 | 44.17 |
| Replace | 65,536 | None | 5,570,662 | 5,046,470 | 70,984 | 78,868 |

These are the middle results of three Release runs of 100 calls each
on Apple silicon. For the 8 MiB till, B writes two 105-byte headers and
eight votes at 77 bytes each. The checkpoint stays in place. List the
same majorities by name with `PaxosNamedRepeat` and `PaxosNamedReplace`.
Where do the extra 43 bytes per batch show up?

## How much does B write to the directory?

B has eight votes above an 8 MiB till. A asks B for one more vote.
Count 182 bytes for the batch and 67 for `current`. Will a retry touch
either file? What if the segment is full?

```sh
cmake --build build-perf --target paxos_disk --parallel 4
disk=./build-perf/benchmarks/paxos_disk
for call in promise vote marker repeat replace rotate checkpoint; do
  "$disk" "$call" 8 1024 8388608 counts
done
"$disk" rotate 65536 1024 8388608 counts
"$disk" checkpoint 65536 1024 8388608 counts
```

[Run one case per process](paxos_disk.cpp). The arguments give the
call, number of live votes, cut, till size in bytes and quorum policy.
Use `sets` to name the same majorities. A cut of zero selects a full
log. Choose a local filesystem with room for two copies and point
`TMPDIR` at it. Each case makes 100 fresh directories.

- **Setup** writes and syncs the fixture and opens B. For a new base
  with a checkpoint, A asks B for a copy. Hold up A's fetch.
- **Call** times the same operation as the in-memory cases above.
  `rotate` fills the segment with 65,536 promises during setup. Time
  a vote for the last command at the new ballot. For a full log, time
  the next promise. `checkpoint` closes one more slot. After the call,
  fetch the page A was waiting for. Check the next page of votes too
  if a checkpoint interrupted a long report.
- **Restart** opens the directory with a new owner, syncs it, reads
  `current`, checks the base and replays every published batch. Check
  the cut and promise. The OS can serve reads from cache.

Here is one Release run on an Apple M3 with APFS on an SSD. The three
voters use count quorums. Each till holds 8 MiB at slot 1,024. Times
are in milliseconds. The two numbers in each pair are the 50th and
99th samples sorted by elapsed time.

| Call | Votes | Written bytes | File / directory syncs | Call p50 / p99 | Restart bytes | Restart p50 / p99 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Promise | 8 | 172 | 2 / 1 | 11.17 / 16.59 | 8,389,568 | 108.47 / 134.98 |
| Vote | 8 | 249 | 2 / 1 | 11.22 / 29.13 | 8,389,645 | 117.58 / 239.31 |
| Marker | 8 | 189 | 2 / 1 | 11.27 / 42.24 | 8,389,585 | 161.21 / 323.49 |
| Repeat | 8 | 0 | 0 / 0 | 0.015 / 0.042 | 8,389,463 | 204.94 / 299.61 |
| Replace | 8 | 960 | 4 / 2 | 20.36 / 59.66 | 8,390,289 | 227.37 / 316.55 |
| Rotate | 8 | 8,389,463 | 3 / 2 | 113.60 / 222.77 | 8,389,463 | 155.56 / 464.23 |
| Checkpoint | 8 | 8,389,378 | 3 / 2 | 211.51 / 317.93 | 8,389,378 | 223.38 / 308.33 |
| Rotate | 65,536 | 13,959,343 | 3 / 2 | 186.98 / 437.29 | 13,959,343 | 217.92 / 527.18 |
| Checkpoint | 65,536 | 13,959,258 | 3 / 2 | 213.80 / 584.65 | 13,959,258 | 205.80 / 560.70 |

The 64-byte command costs 3.89 times its size in file writes. A rotation
pays for every open vote at 85 bytes apiece. The next checkpoint saves
85 bytes by closing one slot. A takeover writes `current` twice. A
restart reads it once.

`encoded` counts batch or base bytes. `written` includes each publication.
[Count successful writes](../tests/support/journal/calls.cpp) and charge
those bytes to `synced` after the file sync succeeds. Files use
`F_FULLFSYNC` on macOS and `fsync` on Linux. Directories use `fsync`.
These counts stop at the system calls. The filesystem and drive can
write more data internally.

`peak_kib` covers the whole process, including fixture construction.
`elapsed_s` spans the 100 trials, including cleanup. For the full window,
rotation took 89.82 seconds and peaked at 101,536 KiB. Setup alone took
344 ms at the median. The checkpoint run took 73.07 seconds and peaked
at 95,392 KiB. Read `setup`, `call` and `restart` percentiles in
nanoseconds in the output. Repeat on your target disk under its usual
load. CI saves a small set of these runs in `disk.txt`.

## Compare runs

[Open the benchmark history](https://quorumkit.org/docs/benchmarks/)
for up to 100 measured commits on `master`. Open a row to see the times
and commit links. [Download the data](https://quorumkit.org/benchmarks.json)
in nanoseconds per operation.

CI runs each in-memory case five times. The job summary compares median wall times
with the latest cached run on `master`. A cache miss skips the comparison.
The published history survives cache eviction. Only pushes to `master`
add measurements.

Download `native-benchmarks` for the raw numbers and medians. Before
blaming a change, repeat the run on the same machine with the same
compiler, Lean toolchain, and build flags.
