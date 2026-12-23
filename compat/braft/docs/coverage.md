---
sidebar_label: Compatibility matrix
---

# Will it speak to my braft?

A useful first question. A useful second question: **will my old braft
read the disk after QuorumKit writes to it?** [Test both directions](./handoff.md)
with the exact build you deploy.

| Surface | What works |
| --- | --- |
| [Disk](./storage.md) | `raft_meta`, shared LevelDB rows, mixed metadata, braft segments and `log_meta`, repair, MurmurHash3 and CRC32C |
| [Snapshots](./snapshots.md) | Manifests, capture, FileService reads by reader ID, download, install, reopen |
| [Raft RPC](./live.md) | Pre-vote, vote, append, snapshot install, leadership transfer over brpc |
| [CLI](./administration.md) | `get_leader`, `snapshot`, `transfer_leader`, `add_peer`, `remove_peer`, `change_peers` with host authorization |
| Membership | Learner catch-up, joint and final voter lists, completing a committed joint change after restart |
| [C++ shim](./shim.md) | Selected `Node`, `StateMachine`, `Iterator`, [file](./files.md), [log](./stores.md), and [snapshot](./node-snapshots.md) calls, depending on build headers and schemas |

## A small addition to the wire

The leader asks, “Does entry 17 match?” The follower says no. Where
should we try next?

| Optional append reply field 1001 | Meaning |
| --- | --- |
| Index at or before 17 | Conflicting term and its first available index |
| Index after 17 | I've compacted 17. Here's my snapshot's term and index. |
| Absent or unusable | Fall back to the stock last index and ordinary backtracking. |

A QuorumKit leader checks the snapshot position against its own log before
probing there. Only success confirms a match. Stock braft ignores 1001.

## Things to catch before rollout

- Preserve the [exact peer ID](./routing.md). Authenticate the sender.
- Disable leader leases across mixed engines. The shim refuses to open
  with `raft_enable_leader_lease` on.
- Witnesses in configuration records or snapshots fail validation.
  With witness-aware headers, local witness IDs and `NodeOptions::witness`
  fail too.
- `Node::reset_peers` returns `ENOTSUP`. An authorized `reset_peer` RPC
  returns `EOPNOTSUPP`. Neither changes voters. See [quorum loss](./handoff.md#recover-after-quorum-loss).
