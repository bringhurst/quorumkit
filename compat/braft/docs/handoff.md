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

## Before rollout

- Use a local filesystem that supports directory locks, atomic rename,
  and durable file and directory sync. The adapter uses `F_FULLFSYNC`
  for file sync on macOS and `fsync` on Linux. Rehearse restart on the
  target storage and verify the application checkpoint and log suffix.
- Check the largest log record that can still be replayed, including
  records written by the old engine. The typed adapter's default entry
  limit is 64 MiB. The append payload limit must be at least the entry
  limit. Set the brpc message and replica queue limits high enough for
  the payload and wire headers. Check that snapshot download limits
  cover the largest checkpoint you will send.
- Set the Raft and file authorization policy for every listener. Keep CLI
  off unless there is a separate policy for administration. Source IP
  checks alone do not verify a peer's identity.
- Keep a stopped copy for rehearsal and recovery. Roll a live group back
  by reopening the latest stores with the old binary. An older copy may
  lack a vote or a log entry that this replica already acknowledged.

## Rolling handoff

Set `raft_enable_leader_lease=false` on every peer before a mixed rollout.
Move lease-based application reads to a path that uses the Raft log before
starting the handoff.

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

## Recover after quorum loss

Bring back enough original voters to form a quorum when possible. Reopen
those replicas with their original IDs and stores. Use a normal voter
change to replace unavailable peers after the group can commit again.

If the quorum is lost for good, recover into a new group. The last
available checkpoint may be missing writes the old group confirmed.
Decide which checkpoint to recover and which writes need reconciliation
before opening the new group to clients.

1. Fence off the old group. Stop its remaining replicas and remove their
   client routes. Keep its stores for recovery and investigation.
2. Choose a new group ID and empty stores. Load the same application
   checkpoint on each new voter. Use `braft::bootstrap` with the same
   voter list and checkpoint index on each replica.
3. Start the new group and verify the recovered application state. Route
   clients to the new group after it can commit writes. Renew sessions
   and fences tied to the old group.

Do not rejoin a recovered old voter to the new group using its old files.
After clients write to the new group, the old stores no longer describe
its history.
