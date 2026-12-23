---
sidebar_label: Snapshot transfers
---

# A one-terabyte snapshot with one new byte

How many bytes do you send? Depends where you put the byte.

`SnapshotDownloadOptions::reuse_local_files` compares names and application
checksums with the last local snapshot. A matching file gets a hard link
in the stage. One huge changed file? Enjoy the transfer. A tiny changed
file beside a huge unchanged one? Much better.

Checksums must identify the full contents. Keep published files read-only.
A hard link counts toward `max_snapshot_bytes` and gives you another way
to accidentally edit yesterday's snapshot.

## Follow one chunk

1. [Authorize the source](./routing.md#the-snapshot-has-its-own-address).
   Download workers reserve bytes with `SnapshotDownloadOptions::rate_limit`
   before asking for a chunk. No credit? Retry the same offset.
2. `LiveReplica::Options::snapshot_read_limit` shares a budget across
   readers. The reader returns `EAGAIN` when it can't fund a read,
   including an indivisible one. On `EAGAIN` retry the same offset after
   100 ms. `install_timeout_ms` limits retries per chunk. Neither budget
   charges for the manifest.
3. Check metadata against the offer. The replica rechecks term and position.
   Install only ahead of commit. Publish before editing the log, keep a
   suffix only at a matching term, then load the application.

## Who takes out the trash?

At startup the live worker holds the directory lock, clears abandoned
`stage.XXXXXX` directories, and checks that published files are regular
and openable before advancing the log base. The application checks the
payload on load.

Call `PruneSnapshots()` under the directory lock with the active index
after capture or restore. It checks the newest published index and listed
files, and skips directories pinned by QuorumKit readers. Stop other
readers yourself.

Or set `LiveReplica::Options::prune_snapshots`. A worker prunes after
restore and new snapshots. The lock stays held until it finishes.
Report maintenance errors through `Callbacks::prune_failed`.

[Have an image store already?](./image-backend.md) Using `braft::Node`?
[See the shim's snapshot callbacks](./node-snapshots.md).
