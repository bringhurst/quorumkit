# Observe a replica

This example opens a single replica in memory and advances its clock to
an election. It passes two samples of `ReplicaView` to a reporting thread.
The reporter writes role and term to spdlog and to OpenTelemetry spans.
It exports gauges for apply lag in entries, snapshot index, the number of
peers with consecutive replication errors, and whether the replica is leader.
The spans mark observations. Their duration does not measure election time.

Install the native QuorumKit SDK first. Use a vcpkg checkout with the baseline
from `vcpkg.json` and run its bootstrap script before using its toolchain.
From the root of the QuorumKit checkout, run:

```sh
cmake -S examples/observability -B build/observability \
  -DCMAKE_TOOLCHAIN_FILE="$VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake" \
  -DCMAKE_PREFIX_PATH=/path/to/quorumkit/sdk
cmake --build build/observability
ctest --test-dir build/observability -V
```

The example exports to local streams. Neither dependency is needed to build
or use the library. A service can run the reporter periodically and choose
its own exporters and resources. Copy the fields needed for reporting while
on the driver thread. Pass them to the reporter through a small queue or a
latest-sample slot. Drop samples when reporting falls behind. Do not call
loggers or exporters from driver callbacks or use observations as authority
for reads. Keep log entries and snapshot payloads out of telemetry.

Time snapshot save and restore at the host I/O boundary. Record duration and
result in the reporter using the host's elapsed clock. The snapshot index
only measures progress. A gauge of peers with errors measures current
replication trouble. It does not count failed RPCs over time.
