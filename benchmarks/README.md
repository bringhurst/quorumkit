# How much does “no” cost?

Ask a follower if it has a leader quorum. No. Ask again with 16,384
peer IDs. Still no. Why did the second answer take so long?

The follower didn't even have a ballot to search. To find the missing
time, follow the question on its way *to* the follower. The C binding
built a Lean array, boxed every ID, and cleaned up after the call.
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

## Two more bets

Now give the same peer the leadership. It has decisions to make about
all those other voters. The next two benchmarks time one decision in
isolation and then a whole conversation with a follower.

- **`CommitSuffix`**. Three voters have 1,024, 512, and 0 entries. All
  are from the current term. How far can the leader commit? Entry 512.
  Each iteration repeats the decision on the same uncommitted suffix.
- **`FollowerCatchUp`**. Give the leader a log of 64-byte commands and
  the follower an empty one. Start the stopwatch at the first probe at
  the log tip. Stop when both have applied the leader's opening no-op.
  Batches carry up to 128 entries. Both drivers run in memory. A virtual
  clock skips the waits.

## What does the line at the sign cost?

Five doors show *Moon*. E wants to read the sign or write a 64-byte
name. Give E the shop to itself. Now let four other writers line up
first. Does E send more packets?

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
the doors before any new name does. E sees Moon on a read. On a write,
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

## Which peer has the winning vote?

`PaxosSelect` asks every acceptor for a promise. The first peer reports
its vote at ballot 5, the next at 4 and so on. Which peer has the command
the new cashier needs? Peer zero. Try 3, 5 and 64 replies. Each iteration
times the C call that checks the replies and selects one source for a
single slot. The host already has the command bytes.

## What does one missing reply cost?

A sends 64-byte orders to B. B votes for every order. Drop the last
acknowledgment. Keep C offline. Try the four cases in
[`paxos_log.cpp`](paxos_log.cpp) with `--benchmark_filter=Paxos`.

- **`PaxosRetry`** times one call at A. Count the packets and their bytes.
- **`PaxosIdle`** calls `Retry()` at B, which has no proposals to send.
- **`PaxosDuplicate`** delivers the last accept again at B. Count the
  bytes B writes to disk and the size of its reply.
- **`PaxosTakeover`** brings C up empty. Start the clock at `Prepare()`.
  Stop when C has processed B's promise and saved its own votes. Count
  bytes written by both peers and all packets through C's first accepts.

The disks hold strings in memory. Times include encoding. The host
pays for delivery and sync separately. The raw JSON records `packets`,
`wire_bytes` and `disk_bytes` for the operations that count them.

Here is a starting point from `b313acb` on Apple silicon. Times are the
median of five Release runs with `--benchmark_min_time=0.15s`.

| Orders | A retry | Retry bytes | B duplicate | Disk bytes | C takeover | Disk bytes | Wire bytes |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 8 | 1.9 µs | 2,176 | 0.85 µs | 746 | 9.8 µs | 1,558 | 3,037 |
| 256 | 62 µs | 69,632 | 13 µs | 21,826 | 298 µs | 43,718 | 91,573 |
| 1,024 | 250 µs | 278,528 | 51 µs | 87,106 | 1,193 µs | 174,278 | 365,749 |

A sent 2,048 packets for the longest log. B wrote 87,106 bytes to
answer with 67. Its idle retry took about 2 ns at both lengths tested.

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

| Orders | Missing | Calls | Packets | Bytes | Time |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 8 | 1 | 1 | 1 | 136 | 229 ns |
| 1,024 | 0 | 1 | 0 | 0 | 4.27 ns |
| 1,024 | 1 | 1 | 1 | 136 | 227 ns |
| 1,024 | 3 | 1 | 3 | 408 | 705 ns |
| 1,024 | 257 | 2 | 257 | 34,952 | 62.0 µs |

Each batch stops at 256 slots or 1 MiB of encoded packets. The byte
limit matters when a large group misses the same sales. Each decision
also costs a reply on first delivery. In this example C sends 67 bytes
per decision it hears about. The table counts only A's retry traffic.

## What did the checkpoint save?

Keep eight live orders. Put the checkpoint at slot 8, then at slot
1,024. Use the same 64-byte name both times. Which operation should
notice the extra thousand sales?

```sh
./build-perf/benchmarks/quorumkit_benchmarks \
  --benchmark_filter='Paxos(Window|Publish)' --benchmark_min_time=0.1s \
  --benchmark_repetitions=5 --benchmark_report_aggregates_only=true
```

`PaxosWindowRetry`, `PaxosWindowIdle`, `PaxosWindowDuplicate` and
`PaxosWindowTakeover` run the four calls above. The two numbers after
each name give the cut and the size of the saved state in bytes. A and
B save their checkpoints before timing starts. C has an empty disk.
Count both directions of each checkpoint transfer and the votes C
writes before sending accepts. These are medians from five Release runs
at `ab7728a` on Apple silicon with the command above.

| Cut | State bytes | A retry | B idle | B duplicate | Disk bytes | C takeover | Disk bytes | Wire bytes |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 8 | 64 | 2.13 µs | 3.45 ns | 2.92 µs | 852 | 49.4 µs | 1,984 | 3,549 |
| 1,024 | 64 | 2.02 µs | 3.50 ns | 2.94 µs | 852 | 49.5 µs | 1,984 | 3,549 |
| 1,024 | 65,537 | 1.98 µs | 3.45 ns | 147 µs | 66,325 | 814 µs | 198,403 | 69,252 |

The extra sales cost no bytes in these calls. A sends 16 packets and
2,336 bytes on every retry. Each copy of the saved state costs space
and time. Pad the name to 65,537 bytes. C now needs a second page for
the last byte. The takeover grows from 21 packets to 23.

`PaxosPublish` times `SaveCheckpoint` at one voter. Start with two
64-byte orders. Save the first name and keep the vote for the second.
The application has already encoded the name. With 64 bytes of state,
publication wrote 257 bytes in 1.00 µs. With 65,537 bytes it wrote
65,730 bytes in 146 µs. The store counts bytes in memory. Include the
cost of encoding receipts and syncing files when sizing a real till.

## Does a lost reply cost a second save?

B has Steve on disk. A sends the same accept again. B checks the
promise, slot, ballot and entry. The earlier save covers the reply.
A higher ballot needs another save even if the name stays the same.

Run the duplicate cases with `--benchmark_filter='Paxos(Window)?Duplicate'`.
These are median wall times from five Release runs on Apple silicon with
`--benchmark_min_time=0.05s`. Each retry wrote zero bytes.

| B's disk | Orders after the cut | Reply bytes | Time |
| --- | ---: | ---: | ---: |
| Full log | 8 | 67 | 223 ns |
| Full log | 256 | 67 | 231 ns |
| Full log | 1,024 | 67 | 232 ns |
| 64 bytes at slot 8 | 8 | 77 | 240 ns |
| 64 bytes at slot 1,024 | 8 | 77 | 240 ns |
| 65,537 bytes at slot 1,024 | 8 | 77 | 240 ns |

## Compare runs

[Open the benchmark history](https://quorumkit.org/docs/benchmarks/)
for up to 100 measured commits on `master`. Open a row to see the times
and commit links. [Download the data](https://quorumkit.org/benchmarks.json)
in nanoseconds per operation.

CI runs each case five times. The job summary compares median wall times
with the latest cached run on `master`. A cache miss skips the comparison.
The published history survives cache eviction. Only pushes to `master`
add measurements.

Download `native-benchmarks` for the raw numbers and medians. Before
blaming a change, repeat the run on the same machine with the same
compiler, Lean toolchain, and build flags.
