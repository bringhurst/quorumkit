---
sidebar_label: Start a live replica
---

# The server is listening. Is the replica ready?

The north office records each leg band by color. On Saturday its
replacement voter opens a listener. A vote request arrives while the
application is loading **red** from a snapshot. Can it answer?

Follow the [three colors](./handoff.md) through a three-voter group.
The worker needs its last vote and the log containing **green**.
The application must load red before it can replay green. Keep the
replica's route closed until both have recovered.

## Bring the pieces up in order

With the packet `Driver` you decide when to deliver the first message.
`LiveReplica` runs that driver on a worker and opens its route for calls
once recovery finishes. Replicas can share a listener and a worker pool,
so one can be serving requests while its neighbor is still opening.
You provide application, snapshot, and authorization callbacks.

1. On a caller-owned brpc server, configure incoming credentials in
   `brpc::ServerOptions::auth`. Give `LiveRuntime::Options::server` the
   server so the runtime can register Raft, file, and CLI services.
2. Start the server. Then open replicas. Each reserves its RPC route,
   locks its [stores](./storage.md), recovers Raft state, prepares the
   application, and loads the published snapshot before accepting calls.
3. On shutdown close replicas and runtime before destroying the server.
   Stop and join the server before clearing registered services.

A replica will also be a **client** of other replicas. Set
`LiveRuntime::Options::client_authenticator` for outgoing Raft and file
calls. Every client on a protected listener must speak the same credential
scheme. The host provides credentials and encryption. Protect both directions
outside the adapter. Use the [project TLS profile](https://github.com/bringhurst/quorumkit/blob/master/AGENTS.md#require-hybrid-post-quantum-cryptography)
on each connection, including reconnects.

Recognizing a client leaves one question: what may it do? Authorize
`RpcAddress::authenticated_user` for the claimed peer or requested file.
[Admin calls](./administration.md) have a separate policy.

## Three surprises on the worker

- **Time passes in your sleep.** The Linux and macOS clock includes
  system suspend. Election and quorum deadlines can expire overnight.
- **A small queue can reject one big packet.** Count and byte limits both
  apply. `LiveReplica::Options::max_queued_rpc_bytes` covers waiting
  bodies and attachments. Leave room for a batch plus headers. `ENOBUFS`
  means it didn't fit. brpc memory and the active call are extra.
- **The voters in the view may be ahead of apply.** For a configuration
  entry, pass its payload to `quorumkit::braft::DecodeConfiguration` in
  `quorumkit/braft/configuration_record.hpp`. A joint record has two lists.

How long did a timer wait for the worker? Set `LiveReplica::Callbacks::timer`
and subtract `scheduled` from `started`. Both are readings of the same
monotonic clock in ms. A heartbeat can postpone an election while the
original wakeup is still in the queue. Count the wakeup once. Check the
voter's term and pre-vote round to see whether it started an election.

A required write or apply failure stops the replica.
[Reopen from disk](/docs/reference/storage) before serving again.

## What happens when a follower waits for disk?

`LiveRuntime::Options::append_workers` sets the number of storage
threads for incoming `AppendEntries` calls. Zero runs saves on the
replica worker. For example, set `replica_workers` to one and
`append_workers` to two. The first two groups share a replica worker
and each gets its own storage thread. Later groups use those threads
in turn.

A follower saves a new term before writing the suffix. It waits for
both saves before applying entries or replying. A heartbeat in the same
term can finish on the replica worker. During a save, that worker can
serve another group. Requests for the busy voter still count toward
its queue limits. Its timers, snapshots and shutdown wait in order.
A failed save stops the voter. Reopen the log to see which bytes made
it to disk.

Custom stores must allow calls from either worker. The driver serializes
those calls. Leader proposals and election votes still run on the
replica worker.

## Can a voter keep applying during a save?

File 1042 says Dave at index 1. The north office starts saving a
snapshot. Alice corrects the name to Steve at index 2 while the writer
is still busy. On restart the application must load Dave and replay
Steve once.

For local snapshots, set `LiveReplica::Callbacks::freeze` to copy the
state or pin an immutable version at the applied index. Return a writer
that owns that version. A snapshot worker calls the writer, syncs its
files and saves the manifest. The replica worker can keep applying
entries. Use `capture` for a callback that needs the live state throughout
the save. Set only one of the two callbacks. A registered snapshot
backend handles its own saves.

Only the replica worker can publish the directory and trim the log.
It checks the cut against the current snapshot. An install that already
covers the cut makes the old save fail with `invalid_argument`. A second
save during a background write reports `operation_in_progress`. A failed
private write leaves the log intact. `Join()` waits for the writer and
the completion callback before it releases the store.

Run `quorumkit-shared-groups` with the [stock braft build](./index.md#stock-braft-tests).
It pauses the writer, commits the correction and closes the north office
route. The south office saves its own file on the same replica worker
before the north office writer resumes.

## Can I read now?

Suppose the worker is running and `Driver::ReadAppliedData()` finds
green. Have we ruled out blue? We've only searched the local log. A
partitioned replica can do that too. For a current value, use a
[read protocol](/docs/reference/reads).
The packet driver supports `CheckReadLease` with the native clock and
voter rules. Keep leases off during a mixed rollout and on the Node shim.

[Add a second route](./routing.md) to the north office. How many
votes can it cast now?
