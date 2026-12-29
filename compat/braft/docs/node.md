---
sidebar_label: Node callbacks and status
---

# Who calls `done()`?

Try the [handoff rehearsal](./handoff.md) with the Node shim. Red came
back from the snapshot and green came back from the log. Now a client
asks the replacement to add blue. Your state machine gets the committed
task and calls `done()` to get the closure. Then it fails to apply blue.
Has the client heard the good news yet?

No. Fetching the closure didn't run it. That distinction matters when
you call `set_error_and_rollback(1)`. Leave the failed entry's completion
to the node, even if you fetched it. Failed apply stops the replica.
Running the closure yourself could give the client two answers.

## Put the calls in order

Rewind to startup and follow the callbacks through a successful run.
Where can we prepare the application for red? When is it safe to tell
the client about blue?

1. Call `quorumkit::braft::AttachNodeServices()` from
   `quorumkit/braft/node_services.hpp` before starting the server.
   The shim's `braft::add_service()` has no way to check who can call
   these services. It returns `-1` and sets `errno` to `EACCES`.

   Set the server authenticator in `brpc::ServerOptions` and
   `client_authenticator` for outgoing calls. In `authorize`, check that
   `authenticated_user` may act as the named sender for this group,
   recipient and method. For file reads, check access to the reader ID.

   Leave `authorize_cli` empty to keep the CLI off. Use
   `NodeOptions::disable_cli` to exclude one node on a shared listener.
2. To rebuild application files, implement `quorumkit::braft::NodeStartup`
  from `quorumkit/braft/node_startup.hpp`. `PrepareApplication` runs with
  the store locked, before snapshot load or apply. An error stops open.
3. `on_start_following` precedes entries from the new leader. `StateMachine`
  and `Iterator` present one committed data entry per apply call. With
  `braft/util.h`, `braft::AsyncClosureGuard` can complete a successful
  apply on a brpc bthread. Keep blocking node calls out of callbacks.
4. `on_stop_following` runs on leader loss, term change, or shutdown.
  `on_shutdown` runs before unlocking. The `Node::shutdown` closure runs after.
  Close nodes before destroying the server.

## Can one voter restart before the first snapshot?

Set `initial_conf` when creating the group. The first leader writes those
voters in its opening log entry. The application gets
`on_configuration_committed` when that entry applies. A later restart can
leave `initial_conf` empty and recover the list from the log or snapshot.

The `quorumkit-first-voter-handoff` test exits after applying the first
write. It reopens the store with an empty list and commits a second write.
It checks all four pairs of stock and shim writers and readers.

## Read the instruments

Once you repeat this with three voters, there's a second explanation
for a slow reply. Is the leader still trying to reach another voter, or
has blue made it all the way into your apply callback?

| Leader status | Meaning |
| --- | --- |
| Pending range and follower progress | Current voters are stable followers. Other targets are unstable. |
| `applying_index` | Entry inside apply right now. Clears on return. |
| `consecutive_error_times` | Failed append and snapshot RPCs. A well-formed append reply clears it. |
| `last_rpc_send_timestamp` | Latest send with a current-term append reply, even a mismatch. Uses braft monotonic time. Zero until then. Snapshot replies don't count. |

To check which peers you expected to see, `Configuration::parse_from`
reads comma-separated peers and streaming prints them in peer order.
The shim also handles tasks, local applied log reads, voter changes,
leadership transfers, and node lifecycle. If the right peers are there
and replication still stalls, [check the limits set at open](./node-options.md).
