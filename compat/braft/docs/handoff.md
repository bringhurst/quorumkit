---
sidebar_label: Roll out and roll back
---

# Can we put braft back?

The Registry records the color of each leg band in the order it went
on. Dave fitted a red band on Friday and a green one on Saturday. On
Sunday he found a goose wearing both. His report adds a third color.

Can Alice roll the north office back to stock braft on Monday without
losing a color? Rehearse with a disposable single-voter group, isolated
from live peers. Use your exact braft build and an application that
appends each color it receives to a list.

Write **red**, take a snapshot, then write **green**. Stop and join the
node and copy its stores. Which color must come back from the log?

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

## What if only one file arrived?

Build the [shim with matching schemas](./shim.md) and enable the
[stock braft tests](./index.md#stock-braft-tests). From the checkout root:

```sh
cmake --build build --target quorumkit_stock_braft quorumkit_braft_cpp_node_test
ctest --test-dir build --no-tests=error --output-on-failure -R '^quorumkit-snapshot-handoff$'
```

The south office needs two files to restore index 12. One holds `1042`.
The other holds `Dave`. The receiver exits as it asks for the second file.
The first file stays on disk. The receiver has yet to publish the snapshot.

Restart the transfer, then commit Alice's correction at index 13. Open
the disk with the other Node library and send a heartbeat. It carries no
application data. Seeing `Steve` once means the receiver found the
correction in its own log. The run checks the same term, vote, voters and
log entry after a transfer that finishes in one pass.

## Before rollout

The three colors fit in one packet. A single voter can finish without
hearing from a peer. Before you try a live group:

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

Run `ctest --test-dir build --no-tests=error -R '^quorumkit-node-handoff$'`
to make the same switch with `braft::Node`. The south office replays
`Dave` from the stock log. It wins the next term, commits `Steve`, saves
a snapshot and appends `checked`. The front desk takes over and appends
`filed`. Stock braft reopens the south office with an empty voter list.
It must load both names from the snapshot and both later entries from
the log before it can confirm the correction.

**Rollback:** transfer leadership first. Stop and join the replacement.
Open the **latest stores** with the old binary. Friday's copy could
lose blue. It could also make the north office forget a vote it granted
on Sunday.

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

[Start the replacement](./live.md). A vote request arrives while the
application is loading red. When can the voter answer?
