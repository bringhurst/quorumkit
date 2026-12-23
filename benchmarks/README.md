# Native benchmarks

Install Google Benchmark (`libbenchmark-dev` on Ubuntu) and the tools
from the [build guide](../website/docs/how-to/build-and-test.md).

```sh
cmake -S . -B build-perf -DCMAKE_BUILD_TYPE=Release -DQUORUMKIT_BUILD_BENCHMARKS=ON
cmake --build build-perf --target quorumkit_benchmarks --parallel 4
./build-perf/benchmarks/quorumkit_benchmarks
```

Each row reports time per operation. The number in the name gives the
input size. Run one family with `--benchmark_filter=CommitSuffix`.

* `ContactArray` calls the C quorum check on a follower. The C binding
  allocates a Lean array and boxes each contact ID. The follower has no
  ballot to search. Compare each size with the empty call to estimate the
  cost of passing the array across the C boundary. This measures elapsed
  time, including cleanup.
* `CommitSuffix` checks how far a leader can advance commit. All entries
  in the uncommitted suffix belong to the current term. Two of three
  voters have the first half. The leader alone has the rest. Each
  iteration checks the same log and match indexes.
* `FollowerCatchUp` starts with an empty follower and a leader with a log
  of 64-byte commands. The timer starts with the first append at the log
  tip. It stops after both replicas apply the opening no-op. Batches hold
  up to 128 entries. Storage runs in memory and the clock advances to
  each deadline without sleeping. This measures the CPU work of both
  drivers with no disk or network delays.

## Compare runs

The Native benchmarks workflow runs each case five times. The job summary
compares the median wall time with the most recent cached run on `master`.
The first run after a cache miss starts a new history. Only pushes to
`master` update the cache. The `native-benchmarks` artifact includes the
raw results and medians.

Shared runners vary in speed. Recheck a slowdown on the same machine
with the same compiler, Lean toolchain, and build flags.
