# How long did that election take?

Run this example and you'll get two spans. Try subtracting their durations.

Congratulations! You've just measured how much longer it took to *look at*
one replica than the other time you looked at the same replica.

## Try it

[Install the SDK](../../website/docs/how-to/build-and-test.md#install-the-library).
Bootstrap vcpkg with the baseline in `vcpkg.json`, set `VCPKG_ROOT`, and
run from the QuorumKit root:

```sh
cmake -S examples/observability -B build/observability \
  -DCMAKE_TOOLCHAIN_FILE="$VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake" \
  -DCMAKE_PREFIX_PATH=/path/to/quorumkit/sdk
cmake --build build/observability
ctest --test-dir build/observability -V
```

We sample `ReplicaView`, jump the clock to an election, and sample again.
A reporting thread writes role and term to spdlog and OpenTelemetry spans.
Both go to local streams. Only the example needs those dependencies.

| Gauge | Read it as |
| --- | --- |
| Apply lag | Committed entries waiting for apply |
| Snapshot index | How far the image goes |
| Peers with consecutive errors | How many peers are having trouble right now |
| Leader | Was I leader when you looked? |

## Want a duration?

Time the operation itself with the host's elapsed clock. For a snapshot,
measure the save or restore around the actual I/O and report the result.

Copy fields on the driver thread. Pass them to a reporter through a small
queue or a latest-sample slot. Drop samples if it falls behind. Keep
loggers and exporters out of driver callbacks, and log entries and image
contents out of telemetry. Never authorize a read from a gauge.
