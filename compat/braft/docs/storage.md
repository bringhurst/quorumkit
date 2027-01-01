---
sidebar_label: Disks and vote records
---

# I found two votes on disk

The north office loses power while Alice is moving the voter's metadata
into LevelDB. On restart she finds two votes. Would you let this voter
rejoin the group?

```text
flat file:  term 9, voted for A
LevelDB:    term 9, voted for B
```

Stop recovery. Even if one file is newer, Alice cannot tell which
candidate has already counted a vote. To see which disagreements the
adapter can repair, follow a vote through both stores.

## Where does a vote live?

A replica can keep its term and vote in a length-prefixed protobuf in
`raft_meta`, in a row of a shared LevelDB database, or in both during
a move. For shared or mixed storage, build with the LevelDB CMake
package and `QUORUMKIT_BUILD_BRAFT_MERGED_META=ON`.

Several replicas in one process can share a database. Give each row
one owner and use the stock key: `group_id`, an underscore, and the
**decimal peer index**. Here's where to put that key for each layout:

| Shim `raft_meta_uri` | Live adapter settings |
| --- | --- |
| `local://` | `StorageDirectories::raft_meta` points to the flat directory. |
| `local-merged://` | Point `raft_meta` at the database. Set `FollowerOptions::merged_meta_key` to the row key. |
| `local-mixed://merged_path=<db>&&single_path=<dir>` | Keep the key, point `raft_meta` at the flat directory and `StorageDirectories::merged_raft_meta` at the database. |

Use one key per flat directory. A mixed write syncs the file first,
then the row. A failure stops the replica. Cut power between those syncs
and the file might say term 9 while the row still says term 8.

Reopen **in mixed mode** to repair both. The higher term wins. In the
same term a vote fills an empty vote. Two different votes for that term
bring us back to the puzzle at the top: recovery stops.

Before dropping either copy, stop the replica and verify agreement.
Before changing engines, stop **all** database users. Stock braft keeps
the database open until process exit. Roll back to the same database
and row.

## Who owns the directories?

A second writer could turn a repairable difference into two conflicting
votes. Use a local filesystem with directory locks, atomic rename, and
durable file and directory sync. Files use `F_FULLFSYNC` on macOS and
`fsync` on Linux. A standard layout puts `log`, `raft_meta`, and `snapshot` beside
one another. The shim creates that layout on first open with local URIs.

For separate paths, create and sync the directories before opening. Never
nest one store inside another. `FollowerOptions::storage_directories`
selects the live paths. It locks them and `data_directory` if set. An
empty snapshot path or shim `snapshot_uri` disables snapshots.

## Why are the old segments still here?

A has five entries in five files. It saves first index 4 in `log_meta`
and loses power before removing files 1 through 3. The marker makes
4 the first readable entry. The old files still take up disk space.

On reopen the segment store takes the writer lock, checks the live log
and syncs the open file and directory. It then removes each closed
segment that ends before 4 and syncs the directory after each removal.
A file holding entries 3 and 4 stays in place. Inspection during voter
retirement leaves all the files alone.

Give the log one private copy of each segment. A second hard link to
an open file would see the next append or tail repair. A closed file
can also change during suffix repair. Recovery refuses a shared segment
before changing the tail or removing old files. Keep the names stable
under the writer lock. The standalone segment reader can still read a
shared copy. [Snapshot files](./snapshots.md) have their own reuse rules.

How much log can A still read? Suppose entry 4 carries two bytes and
entry 5 carries three. Each record has a 24-byte header. On the open
`SegmentLog`, `BytesThrough(3)` gives zero, `BytesThrough(4)` gives 26
and `BytesThrough(5)` gives 53. Entry 3 contributes nothing even if it
shares a file with 4. Ask through the applied index to count the part
that can go into a new snapshot. Subtract that count from the tip's
count for the bytes still waiting for application.

The query uses the in-memory record offsets. It takes no file lock and
reads no blocks. Call it on the log owner. The index must lie between
`FirstIndex() - 1` and `LastIndex()`, inclusive. The query returns no
answer if the log stopped or the count exceeds 64 bits. Measure the
filesystem to find out how much space a deletion released.

If cleanup fails, close the store and check the error. Keep `log_meta`
and the remaining files together. A new open checks the live log again
and finishes the cleanup. Never move the first index back to recover
space.

## Bring your own store

If you already have a store that can make these promises, the live
adapter's `FollowerOptions` accepts two factories. Each store owns its
files and locks. Keep them outside the other directories.

- `FollowerOptions::open_log`: set `storage_directories` with an empty `log` path. Sync
  required writes before success and recovered entries before returning
  from open.
- `FollowerOptions::open_hard_state`: leave both metadata paths empty and `merged_meta_key`
  unset. Sync term and vote together. Load only a durable pair. A repeat
  vote might reuse it without writing.

For the C++ shim see [storage factories](./stores.md). Once the vote
and log agree, [recover a snapshot](./snapshots.md). How much of the
old copy can the new voter reuse?
