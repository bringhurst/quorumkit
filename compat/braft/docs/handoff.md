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

When braft uses separate local storage paths, set
`FollowerOptions::storage_directories` to the existing directories. An empty
snapshot path turns off snapshot storage. Keep each directory outside the
others. The live adapter locks the configured stores and also locks
`data_directory` if set. Create and sync the storage directories before
opening a new replica with this option. QuorumKit does not create missing
configured paths.

The live adapter locks the replica directory and its storage directories.
Stock braft does not take the replica directory lock. The host must prevent
two owners from opening the same files.

## Rolling handoff

Keep a quorum online. Stop and join a follower before opening its directory
with QuorumKit. Keep its group, address, and peer ID. Wait for it to catch up
before switching another voter. To roll back a QuorumKit leader, transfer
leadership first. Stop and join it before reopening the directory with braft.

Use comparable election timeouts across the group. braft derives its
heartbeat interval from its election timeout and
`raft_election_heartbeat_factor`. Set each engine's heartbeat interval well
below the other engine's shortest election timeout.

CI runs a three-voter handoff with stock braft. The two stock voters commit
writes while the third voter is offline. The third voter reopens with
QuorumKit, catches up, and leads a write. It transfers leadership back to
braft before rollback. All three voters apply the same writes in order.

Test with your application and the exact braft build you deploy. Include
interrupted snapshots and membership changes in your rehearsal. The
[compatibility reference](./coverage.md) lists the supported formats.
