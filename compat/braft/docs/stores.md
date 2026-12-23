---
sidebar_label: Log and metadata factories
---

# Who owns the log?

The one-line test: if the shutdown callback deletes the log store, did
you just delete it twice?

## Hand a log to the Node

With `log_entry.h`, `configuration_manager.h`, and the matching protos,
the shim provides `braft::LogEntry`, configuration codecs, and
`braft::ConfigurationManager`. The manager helps callers inspect history.
Raft takes its voters from the replica log.

| How the Node got `LogStorage` | Who closes it? |
| --- | --- |
| `NodeOptions::log_storage`, owned | The Node, before the shutdown closure. `log_uri` is ignored. |
| Same pointer, `node_owns_log_storage=false` | You, after shutdown and join. |
| `log_uri` with `braft::log_storage_extension()` | The Node owns the instance. Keep the registered prototype alive for the process. |

Before `new_instance`, the shim reserves the route and locks the local
metadata and snapshot directories. Create and sync them beforehand.
The log owns separate files and locks. Sync before success. Failed
truncate or short append stops the replica.

For `raft_meta_uri`, register with `braft::meta_storage_extension()`.
The Node opens the log first, calls `new_instance` and `init`, and uses
the [stock row key](./storage.md). Sync term and vote together. A failed
write stops the replica. The same separation and lifetime rules apply.

## Use a factory directly

`braft::LogStorage`, `braft::RaftMetaStorage`, and `braft::SnapshotStorage`
support registered schemes. `create` calls `new_instance`. You own the result and call `init`.
Close it before `destroy`, which calls `gc_instance`. Stores own durability
and locking. See [snapshot factories](./copy.md).

- `braft::LogStorage::create` accepts `local://` with log entry support.
  `init` loads configurations into your manager. Append and truncate sync.
  Reopen after I/O errors. `reset` throws the log away.
- For `braft::RaftMetaStorage::create` with `local://`, create and sync
  the parent. `init` locks the directory. All keys share one pair.
  A missing file starts at term 1.
  Reopen after failed writes. [Shared stores](./storage.md) initialize a
  missing row on first read. Close that row's owner before deleting it.
- With `braft/log.h`, stop the replica and inspect a segment with
  `braft::Segment::load` and `get`. The reader checks checksums and leaves
  even a short final record untouched. No segment writes.
