---
sidebar_label: Roll out and roll back
---

# Can we put braft back?

Let's find out with three writes. Give a disposable single-voter group
one job: append each color it receives to a list. Use your exact braft
build and keep the rehearsal isolated from live peers.

Write **red**, take a snapshot, then write **green**. Stop and join the
node and copy the stores. We've arranged for one color to come back
from the image and one from the log. The third will tell us whether
rollback works.

| Open the copy with | What to check |
| --- | --- |
| QuorumKit `LiveReplica` | Red came back from the image. Green came back from the log. Write **blue**. |
| Stock braft again | All three colors, in order. The election term has advanced. |

If you get red and blue with no green, check whether the replacement
replayed the log after loading the image. If you get two reds, check
whether it replayed the part already in the image.

Change only the engine between runs. Keep the group, peer ID, paths,
and application encoding. Stop and join each owner before opening the
next. Stock braft doesn't honor the adapter's replica directory lock,
so it's up to you to keep a second writer out.

## Before rollout

Three short words fit comfortably into a packet, and our single voter
never had to accept one from a stranger. Before you try a real group:

- Rehearse interrupted snapshots, voter changes, and restart on the
  [target filesystem](./storage.md). Check the [compatibility matrix](./coverage.md).
- Size for the biggest **old** entry you might replay. The typed adapter
  defaults to 64 MiB per entry. Append payload capacity must cover that
  limit. Leave space for headers in brpc and worker queues. Check download
  limits against your largest image.
- Authorize Raft and file traffic. IP checks alone can't establish
  identity. Keep CLI off without a separate admin policy.

## Rolling handoff

The first replacement will spend some time talking to stock peers.
Before touching a voter, move reads onto the Raft log and disable
`raft_enable_leader_lease` everywhere. A lease depends on promises
that every voter has to keep.

The engines also need to agree on what silence means. Use comparable
election timeouts. Stock braft derives heartbeats using
`raft_election_heartbeat_factor`. Keep each engine's heartbeat well below
the other's shortest election timeout.

Now replace one stopped, joined follower at a time. Keep its address
and a quorum online. Wait for catch-up before touching the next voter.

CI runs a three-voter round trip. Two stock peers write while the third
is down. It returns as QuorumKit, catches up, leads a write, then hands
leadership back. All three apply the same sequence.

**Rollback:** remember blue? We want the old program to read the new
writes. Transfer leadership first, stop and join, then open the
**latest stores** with the old binary. Yesterday's copy may be missing
something even more important than blue: a vote you already promised.

## Recover after quorum loss

What if you can't transfer leadership because too many machines are
down? Try restarting enough original voters with their own files and
IDs. Once they can commit, replace lost peers normally.

If the quorum is gone forever, the last checkpoint may lack acknowledged
writes. Choose the recovery point and plan reconciliation.

1. Fence the old group. Stop survivors, remove client routes, preserve disks.
2. [Bootstrap](./bootstrap.md) a new group ID on empty stores with identical
   voters, checkpoint index, and application state on every replica.
3. Verify the state and commit a write before routing clients. Renew
   sessions and fences. Never attach an old voter using its old files.
