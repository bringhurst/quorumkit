---
sidebar_label: Log and metadata factories
---

# Who owns the log?

Your old shutdown callback deletes the log store. You've just relinked
the program against the shim. Did you delete the store twice?

To find out, follow the pointer back to the code that opened the Node.
Two programs can use the very same storage class and have different
answers.

## Hand a log to the Node

The important distinction is whether you handed the Node an instance
or told it how to make one. For an instance you get to choose who owns
it. For a factory, pay attention to the lifetime of the prototype too.

| How the Node got `LogStorage` | Who closes it? |
| --- | --- |
| `NodeOptions::log_storage`, owned | The Node, before the shutdown closure. `log_uri` is ignored. |
| Same pointer, `node_owns_log_storage=false` | You, after shutdown and join. |
| `log_uri` with `braft::log_storage_extension()` | The Node owns the instance. Keep the registered prototype alive for the process. |

If you're using a factory, create and sync the local metadata and
snapshot directories beforehand. The shim reserves the route and locks
those directories before calling `new_instance`. The log owns separate
files and locks. Sync before success. A failed truncate or short append
stops the replica.

For `raft_meta_uri`, register with `braft::meta_storage_extension()`.
The Node opens the log first, calls `new_instance` and `init`, and uses
the [stock row key](./storage.md). Sync term and vote together. A failed
write stops the replica. The same separation and lifetime rules apply.

## Use a factory directly

What if you want to inspect the files without starting a Node? With
`log_entry.h`, `configuration_manager.h`, and matching protos, the shim
provides `braft::LogEntry`, configuration codecs, and
`braft::ConfigurationManager`. The manager helps you inspect history.
Raft still takes its voters from the replica log.

When you call a factory directly, **you** own the result.
`braft::LogStorage`, `braft::RaftMetaStorage`, and `braft::SnapshotStorage`
support registered schemes. `create` calls `new_instance`. Call `init`
before use. Close the instance before `destroy`, which calls `gc_instance`.
Stores own durability and locking. See [snapshot factories](./copy.md).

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
