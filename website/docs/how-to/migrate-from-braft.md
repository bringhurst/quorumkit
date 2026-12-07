# Test a braft handoff

Start with a disposable single-voter group and the exact braft build you
intend to replace. Commit a write that you can verify through the
application. Take a snapshot and commit a second write.

1. Stop and join the braft node. Copy its replica directory for the test.
2. Open the copy with `LiveReplica`. Use the same group, peer ID, and
   application encoding. Point it at the directory containing `log`,
   `raft_meta`, and `snapshot`.
3. Verify that the snapshot and the log suffix restore both writes. Commit
   a third write through QuorumKit.
4. Stop and join QuorumKit. Reopen the copy with braft. Verify all three
   writes and check that the election term advanced across the handoff.

QuorumKit locks the replica directory. Stock braft does not take that lock.
The host must prevent two owners from opening the same files.

This check covers one replica and a fixed configuration. Test mixed voters,
interrupted snapshots, and membership changes before a rolling handoff.
See the [compatibility reference](../reference/compatibility.md) for the
supported peer ID and storage formats.
