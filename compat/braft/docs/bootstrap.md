---
sidebar_label: Bootstrap and removal
---

# The first and last writes on a disk

The Registry has [lost its quorum](./handoff.md#recover-after-quorum-loss).
Alice fences the old group. The checkpoint she can recover lists the
red and green bands. Dave remembers filing blue.

Keep the old disks for reconciliation. Every voter in the new group
must start with the same checkpoint. What if one starts with just red?

## Start an empty replica

Give the new group its own ID and call `braft::bootstrap` **before**
starting it. Each voter needs the same voter list, checkpoint index,
and application state. A common index cannot make two different lists
of colors agree.

Create and sync separate directories first. The log and snapshot stores
must be empty. A lone `log_meta` at index 1 counts as empty. Local URIs
work. Registered logs need the custom log adapter and must start empty
at index 1.

For nonzero `last_log_index`, the snapshot bridge calls application save
at that index. A [registered snapshot store](./node-snapshots.md) gives
the callback its own writer. An empty store returns no reader. The store
owns locks, discards errored writers, and syncs on successful close before
compaction. Bootstrap images use term 1.

### Why did it write `_0`?

You know the group ID and the peer index. Look at `BootstrapOptions`,
though. Where would you put them? It has neither field. Shared, mixed,
and registered metadata therefore use the key `_0`. Other rows stay put.

What you find in that row decides how bootstrap starts. A missing
shared pair starts at term 1 with no vote. A nonzero term and vote
survive, and the initial configuration uses that term.

An existing zero term is the odd case. Bootstrap tries to write term 1
and no vote, then returns `-1` without a log entry. Check the row and
retry only on still-empty stores.

If a failed attempt published an image or wrote entries, keep the replica
offline and retry on fresh empty stores.

## Remove a stopped replica

Keep the old disks until you've finished reconciliation. When you're
ready to retire a replica, close the node and all readers and prevent
restart throughout removal.

When `raft.h` declares `braft::gc_raft_data`, the shim implements it.
It locks local directories and syncs their parents after removal. If
one step fails, the order below tells you what might already be gone:

1. Registered log `gc_instance` gets its URI parameter first.
2. Registered snapshot `gc_instance` runs next. An error leaves local
   stores and vote state in place. After success the shim clears abandoned
   downloads. Unexpected files block removal of `.snapshot-stage`.
3. After local log and snapshot removal and sync, registered metadata
   gets the URI parameter and `GCOptions::vgid`. Validate the key.

Registered stores own locking and durable deletion. Make retries safe.
A later failure can leave earlier directories gone. Retry while stopped.

That curious `_0` key belonged to bootstrap. For merged or mixed
metadata use the stopped replica's existing URI and **real row key**
`group_id + "_" + decimal peer index`. Stop all stock processes sharing
the DB. Only that row goes away. Other QuorumKit rows can stay open.

[Check the new group](./handoff.md#recover-after-quorum-loss) before
routing clients to it. Reconcile Dave's report against the recovered
register before treating blue as missing.
