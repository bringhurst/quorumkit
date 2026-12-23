---
sidebar_label: Node callbacks and status
---

# Who calls `done()`?

A state machine gets a committed task. It calls `done()` to get the
closure. Then apply fails. Has the client heard the good news yet?

No. Fetching the closure didn't run it. If the state machine calls
`set_error_and_rollback(1)`, leave the failed entry's completion to the
node, even if you fetched it. Failed apply stops the replica.

## Put the calls in order

- Register services before starting the server. `braft::add_service()`
  uses a fixed port on a private network, checks the claimed address
  against the source IP, and leaves CLI off. For credentials and policies
  use `quorumkit::braft::AttachNodeServices()` from
  `quorumkit/braft/node_services.hpp`. Set incoming authentication in
  `brpc::ServerOptions`. Authorize Raft, files, and CLI separately.
  An empty CLI policy keeps it off. `NodeOptions::disable_cli` can exclude
  one node on a shared listener.
- To rebuild application files, implement `quorumkit::braft::NodeStartup`
  from `quorumkit/braft/node_startup.hpp`. `PrepareApplication` runs with
  the store locked, before snapshot load or apply. An error stops open.
- `on_start_following` precedes entries from the new leader. `StateMachine`
  and `Iterator` present one committed data entry per apply call. With
  `braft/util.h`, `braft::AsyncClosureGuard` can complete a successful
  apply on a brpc bthread. Keep blocking node calls out of callbacks.
- `on_stop_following` runs on leader loss, term change, or shutdown.
  `on_shutdown` runs before unlocking. The `Node::shutdown` closure runs after.
  Close nodes before destroying the server.

## Read the instruments

| Leader status | Meaning |
| --- | --- |
| Pending range and follower progress | Current voters are stable followers. Other targets are unstable. |
| `applying_index` | Entry inside apply right now. Clears on return. |
| `consecutive_error_times` | Failed append and snapshot RPCs. A well-formed append reply clears it. |
| `last_rpc_send_timestamp` | Latest send with a current-term append reply, even a mismatch. Uses braft monotonic time. Zero until then. Snapshot replies don't count. |

The shim also handles tasks, local applied log reads, voter changes,
leadership transfers, and node lifecycle. `Configuration::parse_from`
reads comma-separated peers. Streaming prints them in peer order.
[Check the settings before open](./node-options.md).
