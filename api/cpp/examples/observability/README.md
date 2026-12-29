# How long did that election take?

The Registry collects two readings from the fee counter. The first says
follower and the second says leader. You get two spans, one for each
reading. Can you work out how long the election took?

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

<!-- Keep the old links into this guide working. -->
<a id="did-ada-pay-twice"></a>

## Did Alice pay twice?

Alice asks for a certified copy of Steve's notice. Three Raft voters
keep the fee book. A follower refuses her request. The leader takes it.
Alice gives the leader one tick to reply. A round trip needs at least
two. The receipt misses her deadline.

What should the chart show if the fee goes through? Run
`build/observability/observe_checkout`. Follow `Raft` in the output:

1. The follower returned `Refused`. The leader returned `Unknown`.
2. A fresh `Read` gives the fee time to commit. The till shows $99.
3. Alice tries again with the same ticket. The till finds her receipt.
   Her balance stays at $99. Count one `Success` for the retry.

That's three submissions and one read. The test clock charges 250 ms
per call, including the time the caller spends in line. Expect four
samples and one second in all. A live caller uses `steady_clock` in
C++ and `System.nanoTime()` in Java. The packet scheduler has its own
clock. Never convert its ticks to elapsed seconds.

The other nine calls cover a lost disk reply, a restart and an
interrupted read at the ABD sign, then a timeout, two attempts and a
balance check at the south office’s Paxos till. Each till has its own book.
The C++ till accepts one ticket. The Java till keys each ticket by
applicant and number.

Compare [the C++ caller](observe_checkout.cpp) with
[the Java caller](../../../java/src/test/java/org/quorumkit/registry/CheckoutMetricsTest.java).
Both in-memory readers sort the measurements and check every row in
[calls.txt](calls.txt). Read a row as name, unit, labels and count.
A histogram ends with the sum in seconds. Run the Java check from
`api/java/` with `./gradlew test --tests org.quorumkit.registry.CheckoutMetricsTest`.

## Did B write the vote twice?

Run `build/observability/observe_io`. A and B keep the fee book.
A opens a ballot and sends the request for Steve. B saves the vote.
The queue drops B's reply. What should change on disk when A asks
again?

1. Each voter saves a 102-byte base and a 99-byte promise.
2. Each saves a 117-byte vote. B answers the retry with its saved vote.
   Expect six saves and `2 * (102 + 99 + 117) = 636` bytes.
3. Count two packets for the prepare, four for the two attempts
   to get the vote and two for the decision. All eight offers cost
   554 bytes. One of those offers failed.

At the sign, A sends three copies of Steve. The first offer fails.
B saves the second copy and loses the disk reply. B stops. After a
restart B answers the third copy. That's three 99-byte packets and
one 106-byte reply. The two initial images and A's write cost
`117 + 117 + 118 = 352` bytes. Count B's 118 bytes under `Failed`.
The error tells us how the store call ended. Reopening tells us what
survived.

The example uses memory disks. Its test clock charges 125 ms per
save. Compare the first collection with [io.txt](io.txt). Now stop
the exporter and run both stories again. Drop the first 17 offers
at the sign. Its batch fills after three saves and 13 offers. The
next eight events still reach the host. `SamplesDropped` goes up by
eight. Read [stalled.txt](stalled.txt) as totals across both runs.
A gap in the samples makes the other counts incomplete.

[The C++ host](observe_io.cpp) and
[the Java host](../../../java/src/test/java/org/quorumkit/registry/HostMetricsTest.java)
repeat each schedule with observation off. They check the order and
bytes of every packet and save, the receipt at the sign and the slot
both tills apply. Only the test keeps the bytes. Give each owner a
fresh batch when the reporter takes the previous one. Let the reporter
record each batch once outside the driver and the store.

<a id="where-did-adas-second-go"></a>

## Where did Alice's second go?

Alice has one second to get a certified copy for Steve. The printer
times out. How long did the fee take?

Run `ctest --test-dir build/observability -V -R '^observe_request$'`.
[The two voters](observe_io.cpp) have already opened a ballot.
Start the clock when Alice submits her 21-byte request. Java writes
two five-byte names, two lengths, a version and an eight-byte number.
C++ submits a string of the same length.

| Time (ms) | What happened |
| ---: | --- |
| 0 to 125 | A saves its vote. The transport drops A's first offer to B. |
| 125 to 375 | A waits for the retry timer. |
| 375 to 500 | B gets the second offer and saves its vote. The transport drops the reply. |
| 500 to 750 | A waits again. The third offer reaches B. B answers from disk. |
| 750 | A announces the decision. Both tills show $99. A gets B's acknowledgment. |
| 750 to 1,000 | The Java printer puts the receipt in the tray. Alice gets no reply. |

Each save costs 125 ms. Each wait costs 250 ms. The test clock
charges nothing for delivery or application. The two saves account
for a quarter second of one successful 750 ms call. Count seven
offers: three accepts and one decision at 93 bytes each, two votes
and an acknowledgment at 67 each. That's 573 bytes including the two
dropped offers. The two journals each get one 133-byte vote.

Both readers check [these seven lines](slow.txt). Run the
[Java checkout](../../../java/src/test/java/org/quorumkit/registry/CheckoutDelayTest.java)
from `api/java/` with `./gradlew test --tests org.quorumkit.registry.CheckoutDelayTest`.
Alice still has her ticket and the till's answer. Try printing again
with the same ticket. The tray holds one receipt and the balance
stays at $99. Only the Java example runs the printer.

## What goes on the same chart?

Start each name with `ExampleApplication.QuorumKit.`. Use your service
name in place of `ExampleApplication` and separate deployments at the
collector. Compare calls in [C++](checkout_metrics.hpp) and
[Java](../../../java/examples/org/quorumkit/registry/CheckoutMetrics.java).
Compare packets and saves in [C++](host_metrics.hpp) and
[Java](../../../java/examples/org/quorumkit/registry/HostMetrics.java).
See the [two input queues](#can-c-get-a-promise) for `QueueDepth`.

| Name | Instrument | Unit | Start and stop | Labels | Lifetime |
| --- | --- | --- | --- | --- | --- |
| `Calls` | Counter | `{call}` | Add one when a call returns or throws. | `Protocol`, `Operation`, `Outcome` | Meter provider |
| `CallDuration` | Histogram | `s` | Time that call from entry through queueing, retries and the final answer or error. | Same as `Calls` | Meter provider |
| `PacketsSent` | Counter | `{packet}` | Count each offer to the transport for one destination, including retries. | `Protocol` | Meter provider |
| `PacketBytesSent` | Counter | `By` | Count the encoded bytes at that offer. Exclude transport framing. | `Protocol` | Meter provider |
| `PacketOffersDropped` | Counter | `{packet}` | Count offers the transport reports dropping. | `Protocol` | Meter provider |
| `SaveDuration` | Histogram | `s` | Time one store call from entry through all syncs until it returns or throws. | `Protocol`, `Outcome` | Meter provider |
| `SaveBytes` | Counter | `By` | Count the image, base or batch handed to that call once at completion. | `Protocol`, `Outcome` | Meter provider |
| `SamplesDropped` | Counter | `{sample}` | When the reporter takes a batch, add the number of samples dropped for lack of room. | `Protocol` | Meter provider |
| `QueueDepth` | Gauge | `{packet}` | Take one view of a peer. Count the packets waiting in each input queue at that instant. | `Peer`, `Protocol`, `Queue` | One sample |

Restarting a peer leaves the totals alone. A new provider starts at
zero. Never split by group, request, payload or error text. Six call
pairs and six outcomes give at most 36 series per call instrument.
The packet, save and sample counters cover ABD and direct Paxos. Each
save instrument has at most four series across `Success` and `Failed`.
Each packet or dropped sample counter has at most two. Keep physical
writes and rotation in the [journal benchmark](../../../../benchmarks/README.md).

| Protocol | Calls on the chart | Packets and saves | Local facts to keep separate |
| --- | --- | --- | --- |
| ABD | `Read`, `Write` | Packets and register images | Query and copy phases, local tag |
| Paxos | `Read`, `Submit` | Packets, bases and batches | Slot and recovery queues, promise, recovery pages, delivered prefix and checkpoint cut |
| Raft | `Read`, `Submit` | None | Election term and the gauges below |
| Fast Paxos | None | None | Invitations, collisions and recovery |
| Ring Paxos | None | None | Route and completed hops |
| BPCon | None | None | Approvals, votes and receipt verification |

A `Read` here asks a quorum. Count `Success` when the caller gets an
answer, including a charge refused by the till. `Refused` covers a
busy queue, a Raft rejection or a Paxos limit. `Timeout` and
`Interrupted` end a read or stop a write before admission. Use
`Unknown` for a write that could still take effect, including a lost
disk reply or interruption after admission. Use `Failed` for other
errors. Finishing an old request adds no sample. Only a new call can
do that.

The [benchmarks](../../../../benchmarks/README.md) also count work inside
a call. A retry at the transport can send many packets. A takeover can
write several batches. The receipt printer can time out after the till
has answered. Keep those counts separate from the caller's result.

## Can C get a promise?

B stops to apply Steve. Another 512 copies of the decision pile up
at B. C wants to take over. How many packets are waiting when C's
prepare joins the queue?

Run `build/observability/observe_inbox`. Look for `QueueDepth` at
`Peer=counter`. Expect 512 in `Slots` and one in `Recovery`. The
first copy is already at the till. When B resumes, C gets its promise
and B answers the repeats. The till sees Steve once. [Both queues](backlog.txt)
[drain to zero](drained.txt).

The [C++ host](observe_inbox.cpp) takes a copy of both sizes on the
owner thread. The [Java reader](../../../java/examples/org/quorumkit/registry/RegistryTelemetry.java)
takes one `client.inbox()` view under the queue lock. The Java test
offers one more decision than B has room for. That refusal adds
nothing to the depth. Two aliases and two queues give at most four
series for `Protocol=Paxos`.

Close the registration and collect again. Both readers should give
no queue readings. A cumulative C++ reader can repeat an old point
after the peer closes. The example asks for just the latest collection
for gauges. Counters and histograms keep their totals.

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
election. [Java](../../../java/examples/org/quorumkit/registry/RegistryTelemetry.java)
reads the latest copy the replica published. Use one reporter per process.
It has room for two aliases, `counter` and `printer`. Each gauge has
at most two series.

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

## Which voter won its second election?

The fee counter and the printer both call their single voter `a`.
If we put `Peer=a` on both readings, the chart can mix one voter's
term with the other voter's role. Give the fee voter `counter` and
the print voter `printer`. Keep each alias through a restart.

Run `ctest --test-dir build/observability -V -R '^observe_groups$'`.
Follow `RaftTerm` and `RaftIsLeader` through three collections:

1. [Both charts open](groups.txt). The counter leads in term 1.
   The printer is still a follower in term 0.
2. Close the counter's gauges. [Only the printer](printer.txt) shows
   up. It wins its election in term 1.
3. Reopen the counter from its disk. [It wins in term 2](reopened.txt).
   The printer still leads in term 1.

[The Java test](../../../java/src/test/java/org/quorumkit/registry/RegistryTelemetryTest.java)
checks the same rows. Close both charts. The next collection has no
readings. The application still owns the meter.

<a id="how-much-did-the-chart-cost-ada"></a>

## How much did the chart cost Alice?

Run `build/observability/observe_cost` in a Release build. A and B
charge 100 fees in each of 100 Paxos groups. A ticket takes four
packets and two saves. How many lines does the reporter put on the chart?

[The example](observe_cost.cpp) runs each group twice on fresh memory
journals. It alternates which run goes first. Both runs start after
prepare. Time one 64-byte request from submission until both tills apply
it and A gets B's reply. Start the next request with no packets in flight.

* `off` runs the charge with observation off.
* `on` adds a fresh batch for the six host events and records the call
  on the caller thread. The example reserves space for all 10,000
  batches before the first charge.
* `report` times a separate thread recording each finished batch after
  the charges. Collection and export fall outside all three intervals.

Here are the medians of five runs on an Apple M3 with Apple Clang 21,
`-O3` and OpenTelemetry C++ 1.29.0. Each run sorts 10,000 elapsed times
per row and reads positions 5,000 and 9,900, counting from one.

| Work | p50 (ns) | p99 (ns) |
| --- | ---: | ---: |
| `off` | 3,375 | 4,000 |
| `on` | 3,958 | 5,209 |
| `report` | 1,125 | 1,250 |

The median charge took an extra 583 ns. Try it on your machine. Disk
syncs and network delays need their own measurements.

Look for six lines: the call count and duration, packet count and
bytes, save bytes and duration. Each request sends 422 bytes and saves
360. The test checks those totals and the number of lines. Putting a
group name on a line would turn six into 600. Timings can vary freely.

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
