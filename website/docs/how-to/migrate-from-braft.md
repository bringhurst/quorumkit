# Test a braft handoff

The Northguard fixture `SwitchesAReplicaFromBraftToQuorumKitAndBack`
runs a single-voter handoff. It stops and joins each engine before the next
one reads the same `log`, `raft_meta`, and `snapshot` directories. It checks
that writes from both engines survive and that the term advances.

```sh
ctest --test-dir <northguard-build> --output-on-failure -R SwitchesAReplicaFromBraftToQuorumKitAndBack
```

Use a copy of the replica directory when testing a new braft build or storage
layout. Keep one owner at a time. QuorumKit locks the directory. Stock braft
does not check that lock.

This test covers the file handoff. The broker still uses braft. A rolling
broker migration and rollback need their own end-to-end tests.
