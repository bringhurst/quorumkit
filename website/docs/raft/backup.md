---
sidebar_label: Copy a saved image
---

# Which fee reached the backup queue?

A keeps the fee total at the National Goose Registry. It saves 7,
then adds 2 and saves 9. The worker starts its copy after A closes.
Which total will the worker get?

## Pin the first image

Start at the checkout root with the [build tools](../how-to/build-and-test.md),
protobuf, zlib and OpenSSL 3.5 or later. The local queue starts disabled.
Enable it for this build and move the installed SDK before compiling the
[C++ example][example].

```sh
work=$(mktemp -d)
cmake -S . -B "$work/build" -DCMAKE_BUILD_TYPE=Release \
  -DQUORUMKIT_BUILD_RAFT_PEER=ON -DQUORUMKIT_BUILD_BACKUP=ON
cmake --build "$work/build" --parallel 4
cmake --install "$work/build" --prefix "$work/stage"
mv "$work/stage" "$work/sdk"
cmake -S api/cpp/examples/raft -B "$work/client" -DCMAKE_PREFIX_PATH="$work/sdk"
cmake --build "$work/client" --target backup_cpp
mkdir -m 700 "$work/queue"
"$work/client/backup_cpp" "$work"
```

```text
Selected 7 at 2
Current 9 at 3
Local copy ready
```

A is the only voter. The example advances its clock from zero to the
first election deadline. A votes for itself and commits its opening entry
at index 1. The next entry adds 7. `Backup::Pin` selects A's published
image through index 2. The later save at index 3 leaves the worker's
copy alone.

Inspect both files. Each starts with a four-byte length and ends with a
four-byte checksum. `test-sum/1` writes the total as decimal digits.
Each of these totals takes one byte immediately before the checksum.

```sh
python3 - "$work" <<'PY'
from pathlib import Path
import sys
import zlib

root = Path(sys.argv[1])
for name in ("queue/morning/image", "office/quorumkit/image"):
    file = (root / name).read_bytes()
    assert int.from_bytes(file[:4], "big") == len(file) - 4
    assert file[4:9] == b"QKRI\x01"
    assert zlib.crc32(file[4:-4]) == int.from_bytes(file[-4:], "big")
    print(name, file[-5:-4].decode())
assert (root / "queue/morning/ready").is_file()
PY
```

```text
queue/morning/image 7
office/quorumkit/image 9
```

## Who owns the copy?

Use a private queue outside the voter directory. Record one instance
name per lifetime of a group. The host checks that enrollment before
pinning. Give each job a fresh name. Both names take 1 to 128 lowercase
ASCII letters, digits, hyphens or underscores.

| C | C++ | Where it runs |
| --- | --- | --- |
| `quorumkit_raft_export_reserve` | Construct `Backup` | Worker. Reserve space for the largest legal image and the ready record. |
| `quorumkit_raft_peer_pin` | `job.Pin(a)` | Voter thread after application work finishes. Select a cut at or above the minimum index. |
| `quorumkit_raft_export_finish` | `job.Finish()` | Worker. Sync the selected image, check the bytes again and publish `ready`. |
| `quorumkit_raft_export_close` | Destroy the job | Last owner. Close on success, refusal or interruption. |

In `api/java`, build with `./gradlew build -Pbackup=true`. Pass an
`org.quorumkit.raft.Backup` and a separate platform-thread executor to
`Replica.exportSnapshot`. The replica owner selects the image between
application batches. The worker syncs the local copy and completes the
returned stage with the selected `CommitPosition`. An empty optional
means no suitable cut was available. Losing the waiter can leave a
ready job. Check its original name.

Python callers enter `with raft.Backup(...) as job` on the worker.
Pass the job to the voter thread for `job.pin(voter)`, which returns a
`LogPosition` or `None`. Hand it back to the worker for `job.finish()`
and leave the block there. A call on the voter never waits for the
worker to finish a file write.

In Rust enable `raft-peer` and pass `raft::BackupOptions` to
`raft::Backup::reserve`. `job.pin(&mut voter)` borrows both handles
and returns an optional position. `job.finish()` consumes the job.
Dropping a job releases the reservation. A job can move to another
thread. The voter stays on its opening thread.

Move a job between threads only after the previous call returns. A queue
has one writer. If no snapshot covers the requested position, C returns
`QUORUMKIT_RAFT_EXPORT_NOT_READY` and C++ returns an empty optional.
Close the reservation and check the applied position before trying again.
A build without the feature returns `QUORUMKIT_RAFT_EXPORT_UNAVAILABLE`.

The example lets the queue use 256 MiB and leaves at least 64 MiB free
at admission. Account for other processes sharing that volume. The local
copy contains plaintext. Protect the directory. A crash can leave private
files without a ready marker. Preserve them for inspection and never
reuse that job name.

`ready` confirms a local copy only. A site recovery needs a verified
copy on independent storage and a receipt outside the lost site. A fee
total alone cannot answer a retry. Include the request IDs and saved
results if clients can lose replies. Never use a queue copy as a voter's
latest disk.

Remove the disposable voter, queue and build when done:

```sh
rm -rf "$work"
```

## Can the next office answer request 41?

Alice pays 7 with request 41. Her reply goes missing. Bob pays 2 with
request 42. Which number should the next office return to Alice?

The [archive exchange][pairs] saves both results through index 3.
Its `receipts/1` fixture starts with a one-byte row count. Each row
uses one unsigned byte each for the request number, fee and result.
Here are all seven bytes in decimal:

```text
2  41 7 7  42 2 9
```

The worker splits the checked image into parts, protects the bytes and
reads each part back from a second directory before publishing the
manifest. It checks both fees and saves a receipt in a separate inventory.
Then the launcher removes the voter and queue. A fresh worker has only
the inventory, recovery key and destination. It checks the selected
manifest and image and passes the seven bytes to the application.

All 25 pairs of C, C++, Java, Python and Rust callers use the same rows.
A retry of 41 returns 7. Reusing 41 for a different fee returns `-1`.
Request 43 adds 1 and returns 10. The two directories share a machine
in this exercise. A site recovery needs independent storage and a way
to recover the key after losing the source.

[Recover the book](recover-book.md) with the installed archive worker.
Remove the first office and check Alice's saved reply on a new disk.

[example]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/examples/raft/backup.cpp
[pairs]: https://github.com/bringhurst/quorumkit/blob/master/tests/interop/raft/backup_pairs.py
