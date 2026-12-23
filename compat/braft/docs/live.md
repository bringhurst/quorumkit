---
sidebar_label: Start a live replica
---

# The server is listening. Is the replica ready?

A TCP connection succeeds. The disk is still loading yesterday's
snapshot. What should the server do with a vote request?

Wait until the replica has a past.

## Bring the pieces up in order

The packet `Driver` takes time and messages from you. `LiveReplica` runs
it on a worker. Replicas can share a listener and a worker pool. You
implement application, snapshot, and authorization callbacks.

1. On a caller-owned brpc server, configure incoming credentials in
   `brpc::ServerOptions::auth`. Give `LiveRuntime::Options::server` the
   server so the runtime can register Raft, file, and CLI services.
2. Start the server. Then open replicas. Each reserves its RPC route,
   locks its [stores](./storage.md), recovers Raft state, prepares the
   application, and loads the published snapshot before accepting calls.
3. On shutdown close replicas and runtime before destroying the server.
   Stop and join the server before clearing registered services.

Set `LiveRuntime::Options::client_authenticator` for outgoing Raft and
file calls. Every client on a protected listener must speak the same
credential scheme. Authorize `RpcAddress::authenticated_user` for the
claimed peer or requested file. You provide credentials and encryption.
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

A required write or apply failure stops the replica.
[Reopen from disk](/docs/reference/storage) before serving again.

## Can I read now?

`Driver::ReadAppliedData()` searches the local log. A partitioned replica
can do that too. For a current value, use a [read protocol](/docs/reference/reads).
The packet driver supports `CheckReadLease` with the native clock and
voter rules. Keep leases off during a mixed rollout and on the Node shim.
