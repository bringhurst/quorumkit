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

## Plot one line per peer

Look for `ExampleApplication.QuorumKit.RaftTerm` in the output. The
single voter at the counter just won its first election. You should see
`Peer: counter` and a value of 1.

For a Geneva MDM dashboard, replace `ExampleApplication` with your
service name. Keep each name to three parts: application, library and
measurement. Split by the `Peer` dimension to compare replicas. A new
term changes the value on the same line.

| Gauge under `ExampleApplication.QuorumKit` | What it measures |
| --- | --- |
| `RaftTerm` | The peer's current election term |
| `RaftIsLeader` | 1 for a leader, 0 for any other role |
| `RaftApplyLag` | Committed entries waiting for the state machine |
| `RaftSnapshotIndex` | Last log index in the snapshot |
| `RaftPeersWithErrors` | Peers with errors since their last valid append reply |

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
