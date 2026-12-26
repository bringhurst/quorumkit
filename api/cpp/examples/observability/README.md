# How long did that election take?

We take a look at a follower, let it win an election, and take another
look. You get two spans, one for each look. Can you work out how long
the election took?

Try subtracting their durations. You've just compared the costs of
reporting two samples. The entire election happened between the samples,
before the reporter even started the first span.

## Try it

[Install the SDK](../../../../website/docs/how-to/build-and-test.md#install-the-library).
Bootstrap vcpkg with the baseline in `vcpkg.json`, set `VCPKG_ROOT`, and
run from the QuorumKit root:

```sh
cmake -S api/cpp/examples/observability -B build/observability \
  -DCMAKE_TOOLCHAIN_FILE="$VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake" \
  -DCMAKE_PREFIX_PATH=/path/to/quorumkit/sdk
cmake --build build/observability
ctest --test-dir build/observability -V
```

Watch the role and term in the output. Each comes from a sample of
`ReplicaView`. Between samples the program jumps the clock straight to
the election. A reporting thread sends the samples to spdlog and
OpenTelemetry on local streams. Only the example needs those dependencies.

## Did Ada pay twice?

Ada buys Steve at a three-voter Raft till. A follower refuses the
order. The leader takes it. Ada gives the leader one tick to reply.
A round trip needs at least two. The receipt misses her deadline.

What should the shop count when the order goes through? Run
`build/observability/observe_checkout`. Follow `Raft` in the output:

1. The follower returned `Refused`. The leader returned `Unknown`.
2. A fresh `Read` gives the order time to commit. The till shows $99.
3. Ada tries again with the same ticket. The till finds her receipt.
   Her balance stays at $99. Count one `Success` for the retry.

That's three submissions and one read. The test clock charges 250 ms
per call, including the time the caller spends in line. Expect four
samples and one second in all. A live caller uses `steady_clock` in
C++ and `System.nanoTime()` in Java. The packet scheduler has its own
clock. Never convert its ticks to elapsed seconds.

The other nine calls cover a lost disk reply, a restart and an
interrupted read at the ABD sign, then a timeout, two attempts and a
balance check at the Paxos gift till. Each till has its own book.
The C++ till accepts one ticket. The Java till keys each ticket by
customer and number.

Compare [the C++ caller](observe_checkout.cpp) with
[the Java caller](../../../java/src/test/java/org/quorumkit/shop/CheckoutMetricsTest.java).
Both in-memory readers sort the measurements and check every row in
[calls.txt](calls.txt). Read a row as name, unit, labels and count.
A histogram ends with the sum in seconds. Run the Java check from
`api/java/` with `./gradlew test --tests org.quorumkit.shop.CheckoutMetricsTest`.

## What goes on the same chart?

Start each name with `ExampleApplication.QuorumKit.`. Use your service
name in place of `ExampleApplication` and separate deployments at the
collector. Both [C++](checkout_metrics.hpp) and
[Java](../../../java/examples/org/quorumkit/shop/CheckoutMetrics.java)
use the following measurements:

| Name | Instrument | Unit | Start and stop | Labels | Lifetime |
| --- | --- | --- | --- | --- | --- |
| `Calls` | Counter | `{call}` | Add one when a call returns or throws. | `Protocol`, `Operation`, `Outcome` | Meter provider |
| `CallDuration` | Histogram | `s` | Time that call from entry through queueing, retries and the final answer or error. | Same as `Calls` | Meter provider |

A restart of the peer leaves both totals alone. A new provider starts
at zero. Never split by group, request, payload or error text. Six
pairs and six outcomes give at most 36 series per instrument.

| Protocol | Calls in the shop | Local facts to keep separate |
| --- | --- | --- |
| ABD | `Read`, `Write` | Query and copy phases, local tag |
| Paxos | `Read`, `Submit` | Promise, recovery pages, delivered prefix and checkpoint cut |
| Raft | `Read`, `Submit` | Election term and the gauges below |
| Fast Paxos | None | Invitations, collisions and recovery |
| Ring Paxos | None | Route and completed hops |
| BPCon | None | Approvals, votes and receipt verification |

A `Read` here asks a quorum. Count `Success` when the caller gets an
answer, including a refusal of credit by the till. `Refused` covers a
busy queue, a Raft rejection or a Paxos limit. `Timeout` and
`Interrupted` end a read or stop a write before admission. Use
`Unknown` for a write that could still take effect, including a lost
disk reply or interruption after admission. Use `Failed` for other
errors. Finishing an old order adds no sample. Only a new call can
do that.

The [benchmarks](../../../../benchmarks/README.md) also count work inside
a call. A retry at the transport can send many packets. A takeover can
write several batches. The receipt printer can time out after the till
has answered. Keep those counts separate from the caller's result.

## Plot one line per peer

Look for `ExampleApplication.QuorumKit.RaftTerm` in the output. The
single voter at the counter just won its first election. You should see
`Peer: counter` and a value of 1.

For a Geneva MDM dashboard, replace `ExampleApplication` with your
service name. Keep each name to three parts: application, library and
measurement. Split by the `Peer` dimension to compare replicas. A new
term changes the value on the same line.

Each collection reads one copy of the owner's view. A gauge reports
that instant. It starts over with the next sample, including the first
one after a restart. [C++](observe_replica.cpp) takes a copy after the
election. [Java](../../../java/examples/org/quorumkit/shop/ShopTelemetry.java)
reads the latest copy the replica published. Use one reporter per shop.
It has room for two aliases, `counter` and `printer`. Each gauge has
at most two series. The C++ example only opens the counter.

| Gauge under `ExampleApplication.QuorumKit` | Unit | Label | Reading |
| --- | --- | --- | --- |
| `RaftTerm` | `{term}` | `Peer` | Current election term |
| `RaftIsLeader` | `1` | `Peer` | 1 for a leader, 0 for any other role |
| `RaftApplyLag` | `{entry}` | `Peer` | Committed entries waiting for the state machine |
| `RaftSnapshotIndex` | `{index}` | `Peer` | Last log index in the snapshot |
| `RaftPeersWithErrors` | `{peer}` | `Peer` | Peers with errors since their last valid append reply, C++ only |

Suppose the last committed index is `2^64 - 1` and the last applied
index is `2^64 - 4`. What should the chart show? Both readers subtract
the unsigned positions first. They cap each reading at `2^63 - 1` to
fit the chart. [Check the four readings](raft.txt). The lag is three.

A Paxos checkpoint can lag thousands of slots behind a fully applied
log. Subtracting the cut from the delivered slot tells you nothing about
apply lag. Leave that gauge out. Keep a failure detector's suspicion
out of the vote count too.

## Want a duration?

Time the operation itself with the host's elapsed clock. For a snapshot,
measure the save or restore around the actual I/O and report the result.

There's a small trap here. Wait for a slow exporter inside the driver
callback and you may end up measuring your exporter. Copy fields on the
driver thread and pass them to a reporter through a small queue or a
latest-sample slot. Drop samples if it falls behind.

Keep loggers and exporters out of driver callbacks, and log entries and
image contents out of telemetry. By the time you see a gauge the leader
may have changed. Never use it to authorize a read.
