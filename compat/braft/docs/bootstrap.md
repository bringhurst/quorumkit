---
sidebar_label: Bootstrap and removal
---

# The first and last writes on a disk

Two operations deserve an unusually quiet afternoon. One invents the
history of a group. The other removes the evidence.

## Start an empty replica

Use `braft::bootstrap` **before** starting a group. Give every voter the
same voter list and application state. Use empty log and snapshot stores.
A lone `log_meta` at index 1 counts as empty. Create and sync separate
directories first. Local URIs work. Registered logs need the custom log
adapter and must start empty at index 1.

For nonzero `last_log_index`, the snapshot bridge calls application save
at that index. A [registered snapshot store](./node-snapshots.md) gives
the callback its own writer. An empty store returns no reader. The store
owns locks, discards errored writers, and syncs on successful close before
compaction. Bootstrap images use term 1.

### Why did it write `_0`?

`BootstrapOptions` has no group or peer. Shared, mixed, and registered
metadata use `_0`. A missing shared pair starts at term 1 with no vote.
An existing zero term causes a write attempt for term 1 and no vote,
then `-1` with no log entry. Check the row. Retry only on the still-empty
stores. A nonzero term and vote survive. The initial configuration uses
that term. Other rows stay put.

If a failed attempt published an image or wrote entries, keep the replica
offline and retry on fresh empty stores.

## Remove a stopped replica

When `raft.h` declares `braft::gc_raft_data`, the shim implements it.
Close the node and all readers. Prevent restart throughout removal.
The shim locks local directories and syncs their parents after removal.

1. Registered log `gc_instance` gets its URI parameter first.
2. Registered snapshot `gc_instance` runs next. An error leaves local
   stores and vote state in place. After success the shim clears abandoned
   downloads. Unexpected files block removal of `.snapshot-stage`.
3. After local log and snapshot removal and sync, registered metadata
   gets the URI parameter and `GCOptions::vgid`. Validate the key.

Registered stores own locking and durable deletion. Make retries safe.
A later failure can leave earlier directories gone. Retry while stopped.

For merged or mixed metadata use the existing URI and **real row key**
`group_id + "_" + decimal peer index`. Stop all stock processes sharing
the DB. Only that row goes away. Other QuorumKit rows can stay open.
