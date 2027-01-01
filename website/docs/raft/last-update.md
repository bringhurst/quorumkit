---
sidebar_label: Stop during replay
description: Compare the Raft log with the last fee the application finished. Reopen the same store after a failed callback.
---

# Which fee reached the book?

A keeps the National Goose Registry's fee book. It saves a snapshot
with Bob's 7 in it. Then it records fees of 2 and 1. The next morning
A loads the snapshot and the book fails on the fee of 2.

Alice sees the driver's applied index at 5. Which fee did the book
finish on this open? Can she get the total back without entering
either fee again?

## Start three times with one disk

From the checkout root on Linux or macOS, install the [native build
tools](../how-to/build-and-test.md), protobuf, zlib and uv. Use Python
3.11 or later. This example needs one process at a time and no network.

```sh
work=$(mktemp -d)
cmake -S . -B "$work/build" -DQUORUMKIT_BUILD_RAFT_PEER=ON -DCMAKE_BUILD_TYPE=Release
cmake --build "$work/build" --parallel 4
cmake --install "$work/build" --prefix "$work/sdk"
lib=libquorumkit_native.so
if [ "$(uname)" = Darwin ]; then lib=libquorumkit_native.dylib; fi
export QUORUMKIT_NATIVE="$work/sdk/lib/$lib"
uv venv --python '>=3.11' "$work/venv"
uv pip install --python "$work/venv/bin/python" ./api/python
python="$work/venv/bin/python"
book=api/python/examples/last_update.py
"$python" -I -Werror "$book" save "$work/a"
"$python" -I -Werror "$book" stop "$work/a"
"$python" -I -Werror "$book" recover "$work/a"
```

Expect three reports:

```text
save COMPLETE image bytes 62
total 10
cut 2 first 3 driver 4
last update term 2 index 4
restored 7 at 2
Fee book offline
cut 2 first 3 driver 5
last update term 2 index 2
restored 7 at 2
total 10
cut 2 first 3 driver 6
last update term 2 index 4
```

The first election writes a no-op at index 1. The snapshot includes
index 2. The log starts at 3. Both later fees have entries in term 2.

On the second open, the new leader commits its opening no-op at 5.
That commits the earlier fees too. The driver queues both fees for the
application. The first callback raises an exception. Python closes the
voter and keeps the last report. The last successful update was the
restore at 2.

Leave the files in `$work/a/quorumkit` together. `identity.v1` names
the voter. `image` holds the snapshot. `raft_meta` holds the term and
vote. `log` holds the first index and the surviving entries. This drill
assumes a single owner and a disk that honors successful syncs. If a
save failed, [inspect the stopped store](./voter-recovery.md#inspect-a-stopped-voter)
before trying another open. A failed save can leave the disk ahead of
the last report.

The third process uses a fresh book. It restores 7, applies 2 and 1,
then checks a quorum before printing 10. A is the only voter, so it
can elect itself and complete the read. The opening no-op at 6 leaves
the last application position at 4.

## Read the report

Each host can copy one view of the log, the candidate image and the
last completed callbacks. Reading the view cannot finish a callback
or release a reply. Use the group's name and the original term and
index when following an update across elections.

| Host | Read one view | After a failure |
| --- | --- | --- |
| C | `quorumkit_raft_peer_diagnostics(peer, &view)` | Copy before close. A zero position means no update. Check `has_log` during reopen. |
| C++ | `peer.GetDiagnostics()` | Read on the owner thread after the exception unwinds. |
| Java | `replica.diagnostics()` | Use the same immutable copy for each field, including after shutdown. |
| Python | `peer.diagnostics` | Read on the opening thread. A failed decode can leave `log` absent. |
| Rust | `peer.diagnostics()?` | Read before dropping the peer, including after a caught panic. |

`last_restore` records a successful activation on this open. Saving a
local snapshot alone leaves it empty. `last_update` includes commands
and activations. A failure during activation can leave the new cut on
disk with no successful restore on this open. Stop that owner. A fresh
owner must load the image again.

## Did the save finish?

A recorded one local save. The application handed it one byte. The
[image header, voter lists and checksum](./processes.md) bring that to
62 bytes. The file has a further four-byte count. Neither restart adds
a save to this report. A learner installing a remote image also has no
local capture to report.

| Host | Read the latest save | Take the next batch |
| --- | --- | --- |
| C | `quorumkit_raft_peer_latest_save` | `quorumkit_raft_peer_take_saves` |
| C++ | `peer.LatestSnapshotSave()` | `peer.TakeSnapshotSaves()` |
| Java | `replica.latestSnapshotSave()` | `replica.takeSnapshotSaves()` |
| Python | `peer.latest_snapshot_save` | `peer.take_snapshot_saves()` |
| Rust | `peer.latest_snapshot_save()?` | `peer.take_snapshot_saves()?` |

Each open starts empty. The batch holds the first 16 attempts after
the last take. Taking it clears the records and the count of later
attempts dropped. A nonzero drop count means the totals are incomplete.
The latest save stays available even after overflow or a failed save.
Read it before releasing the owner. In Java a second thread can take
the batch first.

`trigger` records why the writer started. A direct save reports
`MANUAL`. A [reserved save](./freeze.md) keeps the trigger from its
ticket. Suppose entry 20 reaches the count limit and the age alarm
fires while Alice encodes the book. The save still reports `ENTRIES`,
even if the disk write fails. Look at the reservation result for a
check that skipped the writer.

`owner_ms` uses the event clock, which is virtual here. Encoding and
publication times are parts of the elapsed host time. The native timer
starts after the application has encoded its state. The report omits
work that stopped in the application codec. A skipped step and one
that finished in a single clock tick can both show zero. Check the
outcome first.

| Python outcome | What should Alice do? |
| --- | --- |
| `COMPLETE` | Check the reported cut. Publication and the prefix edit both finished. |
| `REFUSED`, `NO_READER`, `TOO_LARGE` | Check for new applied entries, a compatible reader and the 64 MiB limit. The old cut stays in place. |
| `SELECTION_FAILED`, `ENCODING_FAILED` | Check the owner error and the state format. No new image reached the writer. |
| `UNCHANGED` | The writer failed before switching the file. For a [full private stage](./freeze.md#what-if-the-stage-fills-the-disk) on a running voter, check space at the retry alarm. Preserve a stopped store for a fresh open. |
| `UNCERTAIN` | The rename or directory sync failed. Stop and inspect both the image and log. Either cut can survive. |
| `PUBLISHED_INCOMPLETE` | The image reached disk. Check the log marker on a fresh open. Recovery may still need to finish the cut. |

A successful capture says nothing about an [archive receipt](./backup.md).
Keep the group offline if the required state is missing or cannot be
verified.

## Run the application

[The program][book] jumps a virtual millisecond clock to the next
election deadline. Each fee and the `total/1` snapshot fit in one
unsigned byte. `prepare` checks the byte count before returning a
function that replaces the total. This book has no external effects
and accepts no retries. A service that accepts retries must also
save [the original results](./client-history.md).

```python
"""Which fee did the Registry finish applying before the book failed?"""

import argparse
from collections.abc import Callable

from quorumkit import raft


def show(view: raft.Diagnostics) -> None:
    log = view.log
    if log is None or log.snapshot is None or view.last_update is None:
        raise RuntimeError("Missing cut or application position")

    last = view.last_update
    print(
        f"cut {log.snapshot.index} first {log.first_index} driver {log.applied}"
    )
    print(f"last update term {last.term} index {last.index}")


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("action", choices=["save", "stop", "recover"])
    parser.add_argument("directory")
    args = parser.parse_args()
    now = 0
    total = 0

    def charge(entry: raft.Entry) -> None:
        nonlocal total
        (fee,) = entry.data
        if args.action == "stop" and fee == 2:
            raise OSError("Fee book offline")
        total += fee

    def prepare(image: raft.Entry) -> Callable[[], None]:
        (saved,) = image.data

        def activate() -> None:
            nonlocal total
            total = saved
            print(f"restored {total} at {image.position.index}")

        return activate

    with raft.Peer(
        "fees",
        "a",
        args.directory,
        bootstrap=["a"] if args.action == "save" else None,
        snapshot_format="total/1",
        apply=charge,
        prepare_restore=prepare,
        clock_ms=lambda: now,
    ) as peer:
        now = peer.status.deadline_ms
        try:
            peer.tick()
        except raft.ApplicationError as failure:
            if args.action != "stop" or not isinstance(
                failure.__cause__, OSError
            ):
                raise
            print(failure.__cause__)
            show(peer.diagnostics)
            return

        term = peer.status.term
        if args.action == "save":
            peer.propose(term, bytes([7]))
            peer.snapshot(bytes([total]))
            saves = peer.take_snapshot_saves()
            (saved,) = saves.records
            print(f"save {saved.result.name} image bytes {saved.image_bytes}")

            peer.propose(term, bytes([2]))
            peer.propose(term, bytes([1]))

        if not peer.check_read(peer.begin_read(term)):
            raise RuntimeError("Wait for a quorum")
        print(f"total {total}")
        show(peer.diagnostics)


if __name__ == "__main__":
    main()
```

Each process closes the voter on leaving the `with` block. Remove the
example store and local SDK when you finish:

```sh
unset QUORUMKIT_NATIVE
rm -rf "$work"
```

[book]: https://github.com/bringhurst/quorumkit/blob/master/api/python/examples/last_update.py
