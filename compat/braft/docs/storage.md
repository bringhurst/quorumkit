---
sidebar_label: Disks and vote records
---

# I found two votes on disk

```text
flat file:  term 9, voted for Alice
LevelDB:    term 9, voted for Bob
```

Pick the newer file? Flip a coin? Please stop. There's no safe tiebreaker
for two different votes in one term.

## Where does a vote live?

The flat `raft_meta` file holds a length-prefixed protobuf. A second
option puts each replica's term and vote in one row of a shared database.
Use `QUORUMKIT_BUILD_BRAFT_MERGED_META=ON` and the LevelDB CMake package
for shared or mixed storage. The stock row key is `group_id`, an
underscore, and the **decimal peer index**. One owner per row. Several
replicas in one process can share the database.

| Shim `raft_meta_uri` | Live adapter settings |
| --- | --- |
| `local://` | `StorageDirectories::raft_meta` points to the flat directory. |
| `local-merged://` | Point `raft_meta` at the database. Set `FollowerOptions::merged_meta_key` to the row key. |
| `local-mixed://merged_path=<db>&&single_path=<dir>` | Keep the key, point `raft_meta` at the flat directory and `StorageDirectories::merged_raft_meta` at the database. |

One key per flat directory. Mixed writes sync the file first, then the
row. Failure stops the replica. Reopen **in mixed mode** to repair both:
higher term wins, a vote fills an empty vote in the same term, conflicting
votes stop recovery. Stop and verify agreement before dropping either copy.

Stop **all** database users before changing engines. Stock braft keeps it
open until process exit. Roll back to the same database and row.

## Who owns the directories?

Use a local filesystem with directory locks, atomic rename, and durable
file and directory sync. Files use `F_FULLFSYNC` on macOS and `fsync` on
Linux. A standard layout puts `log`, `raft_meta`, and `snapshot` beside
one another. The shim creates that layout on first open with local URIs.

For separate paths, create and sync the directories before opening. Never
nest one store inside another. `FollowerOptions::storage_directories`
selects the live paths. It locks them and `data_directory` if set. An
empty snapshot path or shim `snapshot_uri` disables snapshots.

## Bring your own store

The live adapter's `FollowerOptions` accepts two factories. Each store
owns its files and locks. Keep them outside the other directories.

- `FollowerOptions::open_log`: set `storage_directories` with an empty `log` path. Sync
  required writes before success and recovered entries before returning
  from open.
- `FollowerOptions::open_hard_state`: leave both metadata paths empty and `merged_meta_key`
  unset. Sync term and vote together. Load only a durable pair. A repeat
  vote might reuse it without writing.

For the C++ shim see [storage factories](./stores.md).
