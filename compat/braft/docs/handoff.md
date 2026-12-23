---
sidebar_label: Roll out and roll back
---

# Can we put braft back?

Find out before taking it out.

Make a disposable single-voter group with your exact braft build. Write
**red**, take a snapshot, then write **green**. Stop and join the node.
Copy the stores. Keep the rehearsal isolated from live peers.

| Open the copy with | What to check |
| --- | --- |
| QuorumKit `LiveReplica` | Red came back from the image. Green came back from the log. Write **blue**. |
| Stock braft again | All three colors, in order. The election term has advanced. |

Keep the group, peer ID, paths, and application encoding. Stop and join
each owner before opening the next. Stock braft doesn't honor the
adapter's replica directory lock. You enforce single ownership.

## Before rollout

- Rehearse interrupted snapshots, voter changes, and restart on the
  [target filesystem](./storage.md). Check the [compatibility matrix](./coverage.md).
- Size for the biggest **old** entry you might replay. The typed adapter
  defaults to 64 MiB per entry. Append payload capacity must cover that
  limit. Leave space for headers in brpc and worker queues. Check download
  limits against your largest image.
- Authorize Raft and file traffic. IP checks alone can't establish
  identity. Keep CLI off without a separate admin policy.

## Rolling handoff

Disable `raft_enable_leader_lease` everywhere first. Move reads onto the
Raft log. Keep a quorum online. Replace one stopped, joined follower at a
time. Keep its address. Wait for catch-up before touching the next.

Use comparable election timeouts. Stock braft derives heartbeats using
`raft_election_heartbeat_factor`. Keep each engine's heartbeat well below
the other's shortest election timeout.

CI runs a three-voter round trip. Two stock peers write while the third
is down. It returns as QuorumKit, catches up, leads a write, then hands
leadership back. All three apply the same sequence.

**Rollback:** transfer leadership first, stop and join, then open the
**latest stores** with the old binary. Yesterday's copy may be missing a
vote you already promised.

## Recover after quorum loss

Prefer restarting enough original voters with their own files and IDs.
Once they can commit, replace lost peers normally.

If the quorum is gone forever, the last checkpoint may lack acknowledged
writes. Choose the recovery point and plan reconciliation.

1. Fence the old group. Stop survivors, remove client routes, preserve disks.
2. [Bootstrap](./bootstrap.md) a new group ID on empty stores with identical
   voters, checkpoint index, and application state on every replica.
3. Verify the state and commit a write before routing clients. Renew
   sessions and fences. Never attach an old voter using its old files.
