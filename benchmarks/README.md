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

## Which peer has the winning vote?

`PaxosSelect` asks every acceptor for a promise. The first peer reports
its vote at ballot 5, the next at 4 and so on. Which peer has the command
the new cashier needs? Peer zero. Try 3, 5 and 64 replies. Each iteration
times the C call that checks the replies and selects one source for a
single slot. The host already has the command bytes.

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
