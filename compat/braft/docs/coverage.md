---
sidebar_label: Compatibility matrix
---

# Will it speak to my braft?

On Saturday the north office voter answers heartbeats and saves the
color of a new leg band. Half an hour later Alice needs to roll back.
**Can the old braft binary read that disk?**

Use this list to pick what to [test in both directions](./handoff.md)
with the exact build you deploy. Start with the files you need to
recover, then follow a request from the network into your application.

| Surface | What works |
| --- | --- |
| [Disk](./storage.md) | `raft_meta`, shared LevelDB rows, mixed metadata, braft segments and `log_meta`, repair, MurmurHash3 and CRC32C |
| [Snapshots](./snapshots.md) | Manifests, capture, FileService reads by reader ID, download, install, reopen |
| [Raft RPC](./live.md) | Pre-vote, vote, append, snapshot install, leadership transfer over brpc |
| [CLI](./administration.md) | `get_leader`, `snapshot`, `transfer_leader`, `add_peer`, `remove_peer`, `change_peers` with host authorization |
| Membership | Learner catch-up, joint and final voter lists, completing a committed joint change after restart |
| [C++ shim](./shim.md) | Selected `Node`, `StateMachine`, `Iterator`, [file](./files.md), [log](./stores.md), and [snapshot](./node-snapshots.md) calls, depending on build headers and schemas |

## A small addition to the wire

The leader asks the north office whether entry 17 matches. The reply
says no. A conflicting entry might send the leader back to 16. A
snapshot that already covers 17 could send it forward. Where should
it try next?

| Optional append reply field 1001 | Meaning |
| --- | --- |
| Index at or before 17 | Conflicting term and its first available index |
| Index after 17 | I've compacted 17. Here's my snapshot's term and index. |
| Absent or unusable | Fall back to the stock last index and ordinary backtracking. |

Stock braft ignores field 1001. A QuorumKit leader can use the extra
information to pick its next probe after checking the snapshot position
against its own log. Either way, only a successful append confirms a
match.

## Things to catch before rollout

A lease depends on how long the other voters wait before starting an
election. Check these assumptions before mixing engines:

- Preserve the [exact peer ID](./routing.md). Authenticate the sender.
- Disable leader leases across mixed engines. The shim refuses to open
  with `raft_enable_leader_lease` on.
- Witnesses in configuration records or snapshots fail validation.
  With witness-aware headers, local witness IDs and `NodeOptions::witness`
  fail too.
- `Node::reset_peers` returns `ENOTSUP`. An authorized `reset_peer` RPC
  returns `EOPNOTSUPP`. Neither changes voters. See [quorum loss](./handoff.md#recover-after-quorum-loss).

To see field 1001 earn its keep, [drop the reply just before a follower
compacts its log](./simulation.md).
