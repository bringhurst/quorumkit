---
sidebar_label: 'Java: OpenTelemetry metrics'
description: Measure a Java checkout with OpenTelemetry. Count calls, retries and saves, then find out where the deadline went.
---

# Did Alice pay twice?

Alice files request 7 for a certified copy. After 250 ms she gives up.
Her second attempt takes 50 ms and brings back the receipt. How many
calls belong on the chart? How many dollars came out of the fund?

Start with the [checkout](./checkout.md). Wrap the sign and fee book
with [CheckoutMetrics][calls]. Pass your `OpenTelemetry` instance to the
constructor. Use `metrics.sign(sign)` and `metrics.fees(fees)` when
building `Checkout`. The application owns the meter, the clients and the printer.
The example uses the OpenTelemetry API. The client JARs have no telemetry
dependency.

## Count the calls

Time `submit` on Alice's thread. A recovering voter can apply the same
request again. A timer inside the state machine would count the replay.

| Attempt | `Outcome` | `Calls` | `CallDuration` in seconds |
| --- | --- | ---: | ---: |
| First | `Unknown` | 1 | 0.250 |
| Same ticket | `Success` | 1 | 0.050 |

Two calls, one charge. The till recognizes the ticket. A packet retry
inside either call adds no call sample. Both instruments start with
`ExampleApplication.QuorumKit.`. Use your service name in place of
`ExampleApplication`. Split the chart by `Protocol`, `Operation` and
`Outcome`. A new meter provider starts the totals at zero.

Count ABD reads and writes, Raft and Paxos reads and submissions.
Use `metrics.write(sign, name, time)` for a sign change and
`metrics.balance(leader, time)` for a quorum read. The [shared table][table]
gives the units and outcomes for C++ and Java. Try [the same thirteen
calls][thirteen] in both languages. Both readers check the same counts,
labels and durations.

<span id="follow-a-slow-order" />

## Follow a slow request

Give Alice a second to pay the fee and print the receipt. The transport
drops the first offer to B and loses B's reply to the next one. How
much time is left for the printer?

[HostMetrics][host] counts both of B's replies and one vote save at B.
Call `batch.packet(bytes, queued)` for each offer and wrap each journal
write with `batch.save(data.length, () -> disk.save(next, data))`.
Hand each finished batch to the reporter once. It calls `record` off the
owner thread. A full batch drops samples. The host keeps processing
packets and saves.

[Follow three attempts][slow] through one 750 ms call. The printer puts
the receipt in the tray and misses the remaining 250 ms deadline. Alice
can retry the print with the same ticket. Check the tray and the balance
in [CheckoutDelayTest][delay].

## Check a peer during the delay

Give [RegistryTelemetry][recorder] your `OpenTelemetry` instance. Call the
result `recorder`. Register each peer under a stable alias, such as
`RegistryTelemetry.Peer.COUNTER` or
`RegistryTelemetry.Peer.PRINTER`. Two groups can both call their voter `a`.
Each chart needs its own alias. [Follow both voters][groups] through
an election, a restart and a second election.

- **Raft:** Pass `replica::status` to `recorder.observe` after the alias.
  One call per collection gives the term, leader flag, apply lag and
  snapshot index. Plot `ExampleApplication.QuorumKit.RaftTerm` by `Peer`
  to [follow an election][election].
- **Paxos:** Pass `client::inbox` to `recorder.observeInbox` after the alias.
  Plot `ExampleApplication.QuorumKit.QueueDepth` by `Queue`. Can C
  [get a promise][queues] while the slot queue is full?

Close the registration before closing its peer or reusing its alias.
A collection already underway can finish with its last observation.

Trace a $3 fee with `recorder.trace("registry.charge", () -> replica.submit(3L))`.
For coordination, pass `recorder.traceExchanges(endpoint)` to `Coordination.connect`.
Keep names fixed. Leave request IDs, commands, replies and exception
messages out of telemetry. A failed span records the caller's experience.
The fee can still commit.

## Run the checks

From `api/java/` with the [Java build tools](./correction.md#getting-started):

```sh
./gradlew test --tests org.quorumkit.registry.CheckoutMetricsTest \
  --tests org.quorumkit.registry.HostMetricsTest \
  --tests org.quorumkit.registry.CheckoutDelayTest \
  --tests org.quorumkit.registry.RegistryTelemetryTest
```

The tests read the instruments in memory. Try [stopping the exporter][stall].
Which count tells you that the chart missed a save?

[calls]: https://github.com/bringhurst/quorumkit/blob/master/api/java/examples/org/quorumkit/registry/CheckoutMetrics.java
[host]: https://github.com/bringhurst/quorumkit/blob/master/api/java/examples/org/quorumkit/registry/HostMetrics.java
[delay]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/test/java/org/quorumkit/registry/CheckoutDelayTest.java
[recorder]: https://github.com/bringhurst/quorumkit/blob/master/api/java/examples/org/quorumkit/registry/RegistryTelemetry.java
[table]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/examples/observability/README.md#what-goes-on-the-same-chart
[thirteen]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/examples/observability/README.md#did-alice-pay-twice
[slow]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/examples/observability/README.md#where-did-alices-second-go
[election]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/examples/observability/README.md#plot-one-line-per-peer
[groups]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/examples/observability/README.md#which-voter-won-its-second-election
[queues]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/examples/observability/README.md#can-c-get-a-promise
[stall]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/examples/observability/README.md#did-b-write-the-vote-twice
