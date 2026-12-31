---
sidebar_label: Snapshot transfers
---

# A one-terabyte snapshot with one new byte

The north office has yesterday's snapshot of the band register. Today
Dave changed one byte. How much data does the replacement need to fetch
from the front desk?

Turn on `SnapshotDownloadOptions::reuse_local_files`. The downloader
compares file names and application checksums with the last local
snapshot. Put the byte in one huge file and you'll transfer a terabyte.
Put it in a tiny file beside a huge unchanged one and the downloader
can hard-link the huge file into the stage.

That shortcut comes with two rules. The checksum must cover the full file
and published files must stay read-only. Authenticate the source before
trusting the manifest. Editing a linked file
would also edit yesterday's snapshot. A link saves network traffic and
still counts toward `max_snapshot_bytes`.

## Did the timer save the fee?

Set `LiveReplica::Options::snapshot_interval_ms` to schedule local saves.
The default of zero leaves capture to the caller. A request below
`snapshot_min_index_gap` returns success without writing a new image.
The gap counts applied entries since the last cut, including no-ops.

Use `LiveReplica::Callbacks::captured` to follow each request. It runs
on the replica worker before the manual completion. Copy the result
and let the worker continue. CLI requests count as manual saves.

| Outcome | What the owner knows |
| --- | --- |
| `kSaved` | Publication and the log edit finished. `cut` names the new term and index. |
| `kSkipped` | The gap was too small. `cut` names the current snapshot, or zero before the first save. |
| `kFailed` | `error` records the failure. `cut` is empty. Check the files on reopen after an uncertain publication. |

Suppose the first timer fires after A applies the opening entry and
Bob's fee. The disk fills while A writes the private copy. The owner
sees `kFailed`. Free some space and the next interval can save the fee
at index 2. A manual request at the same index reports `kSkipped`.

## Which directory survived the rename?

A saves Bob's fee at index 2. The filesystem reports `EIO` while
renaming the stage. The complete image may already have the name
`snapshot_00000000000000000002`. Stop the voter. Keep both directories
and the log until recovery checks the names and syncs the parent.

`StagedSnapshot::Publication()` returns `kUncertain` on this error or
a failed parent sync. A failure before the rename leaves `kUnchanged`.
Only `kPublished` confirms the new name. On reopen A can load the fee
from the published image. If the rename never happened, A needs to learn
the committed position and replay the fee from the log.

## How many files can I send?

Each empty file needs an inode and a request. A transfer can list up to
4,096 files and 4,096 distinct parent directories. Each path can have
64 parts, including the filename. All paths together can use 4 MiB.

The receiver checks the manifest before creating a staging directory.
The same limits apply when you save a new snapshot. You can still open
older snapshots on disk.

## Follow one chunk

Even our tiny changed file has to cross the network. What could keep
the first chunk waiting? There are two budgets, one at each end.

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

If the transfer fails, `LiveReplica::Callbacks::download_failed` gives
the receiving voter the offered term and index and the file error.
For example, a retry window can expire at offset 4. The callback runs
once on the replica worker with `timed_out`. A retry that succeeds
within the window produces no error. Copy the fields before returning.

The driver still checks its current term and commit index before it
answers the sender. A later commit can cover a cut whose download failed.

## Who takes out the trash?

Suppose the receiver crashes after downloading the chunk. Who knows
whether that directory holds a usable image?

At startup the live worker holds the directory lock, clears abandoned
`stage.XXXXXX` directories, and checks that published files are regular
and openable before advancing the log base. The application checks the
payload on load.

Old published images need more care. Someone might still be reading
one. Call `PruneSnapshots()` under the directory lock with the active
index after capture or restore. It checks the newest published index
and listed files, and skips directories pinned by QuorumKit readers.
Stop other readers yourself.

To automate that check, set `LiveReplica::Options::prune_snapshots`.
A worker prunes after restore and new snapshots. The lock stays held
until it finishes. A busy reader or a file error leaves the cut pending.
The owner schedules another pass one second later, even if the voter
receives no commands. If the active snapshot changes, the next pass
checks it again before removing anything.

`Callbacks::pruned` reports the active index, files removed, busy
generations and bytes still pinned after a successful pass. File counts
include the manifest. A hard link counts once per name. Check allocated
blocks on the volume to see how much space actually came back. Watch
`Callbacks::prune_failed` for errors. The voter keeps running during a
cleanup retry. Leave automatic cleanup off if a reader can access the
files without taking a `SnapshotFiles` lease.

For `braft::Node`, see the [snapshot callbacks](./node-snapshots.md).
An [image store](./image-backend.md) can own cleanup and reader lifetimes.
Can it answer a retry for yesterday's byte after Dave saves the change?
