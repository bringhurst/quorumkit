---
sidebar_label: Recover a fee book
---

# Can the new office answer Alice's retry?

A records fees at the National Goose Registry. Alice pays 7 on request
41 and loses the reply. Bob pays 2 on request 42. The office closes
with 9 on the books. After a move to a new building, Alice asks again
about 41. Which number should she get?

Run a local recovery drill. Save both replies, copy the book to an
archive and remove the original voter and queue. The new office starts
with one computer and no client route. Check the reply there before
letting anyone pay another fee.

## Decide whether to import

Use this procedure only for a **permanently lost and fenced** native
Raft group. If the original quorum can serve, use [normal voter
replacement](../java/membership.md). If A has its current disk, follow
[ordinary recovery](voter-recovery.md). A timeout can mean a partition.
A failed reopen calls for inspection. Neither authorizes a new group.

Before a real import, stop the old processes, restarts and controllers.
Fence their peer and client routes and their access to external writers.
Check each fence. Keep surviving disks for review. Give one operator a
durable reservation for the new group and its first voter. A local
writer lock protects one directory. The operator has to prevent a second
assignment on another machine and rollback of the approval record.

## Save 9 through index 3

Use a fresh Bash shell at the checkout root with the [build tools](../how-to/build-and-test.md),
protobuf, zlib and OpenSSL 3.5 or later. Keep the shell open. Each
command runs to completion. The [book program][book] uses the installed
C++ SDK. The [archive worker][worker] runs in a separate process.

```sh
set -euo pipefail
umask 077
work=$(mktemp -d)
cmake -S . -B "$work/build" -DCMAKE_BUILD_TYPE=Release \
  -DQUORUMKIT_BUILD_RAFT_PEER=ON -DQUORUMKIT_BUILD_BACKUP=ON
cmake --build "$work/build" --parallel 4
cmake --install "$work/build" --prefix "$work/stage"
mv "$work/stage" "$work/sdk"
cmake -S api/cpp/examples/raft -B "$work/client" -DCMAKE_PREFIX_PATH="$work/sdk"
cmake --build "$work/client" --target book_cpp
archive="$work/sdk/bin/quorumkit-archive"
book="$work/client/book_cpp"
mkdir "$work/queue" "$work/store" "$work/inventory" "$work/control" "$work/east"
openssl rand -out "$work/control/winter.key" 32
captured=$(date -u +%s)000
"$book" save "$work"
```

```text
fees at 3, total 9
```

A is the sole voter in `fees`. Its clock advances to the first election
deadline. A applies its opening entry at index 1 and the two fees at
indices 2 and 3. It [pins the published image](backup.md) and closes.
The worker finishes the local copy in `queue/morning`. The application
format `receipts/1` includes both request numbers, fees and saved results.

The drill records the start of the save in UTC milliseconds, rounded
down to the second. Keep that value with the job for every retry. The
queue limit is 256 MiB. Leave another 64 MiB free for other writes.
These directories share a disk for the exercise. Provision independent
storage for the archive, inventory and recovery material before relying
on them after a site loss. Protect plaintext in the queue and workspace.

## Publish the receipt

```sh
enrollment=("$work/inventory" west district-2026 fees)
job=("${enrollment[@]}" morning)
budget=(268435456 67108864)
site=("$work/store" winter "$work/control/winter.key")
upload=("${job[@]}" "$work/queue" receipts/1 3 "$captured" "${budget[@]}" "${site[@]}")
"$archive" publish "${upload[@]}" "$book"
"$archive" status "${job[@]}" > "$work/control/receipt"
"$archive" list "${enrollment[@]}"
```

Look for `morning term 2 index 3` on both lines. The receipt also gives
the capture time, confirmation time and a 128-digit hexadecimal digest
of the protected manifest. `district-2026` identifies this lifetime of
`fees`. Give the replacement a fresh instance even if the office later
moves back.

The worker runs the application check before upload. It protects each
part with AES-256-GCM and reads it back by name. It publishes the
manifest last. It reads the whole image back, checks the application
again and syncs the receipt in the inventory. If the answer goes
missing, repeat `publish` with the same arguments and local queue.
A later snapshot needs a new job name.

Run `"$archive" --help` for the argument order. One invocation has a
five-minute deadline. A blocked file system call can outlast it. Stop
the worker before canceling a job with `"$archive" cancel "${upload[@]}"`.
If manifest creation has started, cancellation fails. Repeat `publish`
to reconcile the exact key. Keep all parts for review. `preview` shows
expiry candidates and protected copies without deleting anything.

## Lose the first office

Record an outage target and how much work the operator accepts losing.
The drill knows every call through index 3. In a real outage compare
the selected position with independent receipts and committed positions
from the same instance. List later charges, missing replies and uncertain
external effects. Mark gaps unknown. The age of this file alone cannot
tell you how much work is missing.

```sh
rm -rf "$work/office" "$work/queue"
manifest=$(awk '{print $NF}' "$work/control/receipt")
"$archive" verify "${job[@]}" "$manifest" "${site[@]}" "$book"
confirmed=$(awk '{print $9}' "$work/control/receipt")
"$archive" preview "${enrollment[@]}" "$confirmed" restore:morning
```

Expect the same receipt and a review with `keep morning term 2 index 3`.
`verify` leaves every voter closed. `restore:morning` marks the job as
in use for this preview. Maintain that hold in the operator's inventory
through the next independent backup. Stop publishers and restores before
any deletion review.

## Approve one new group

In this exercise the old office is gone. Alice holds generation 5 of the
assignment for `district-2027`. The new group is `fees-east`. A, B and C
are new identities on its own routes. `approval-1`, `fenced-1` and
`loss-1` stand for the operator's separate authorization, fence checks
and loss review. The worker records those references. The operator must
verify the records and keep the ticket outside the workspace.

```sh
plan=("${job[@]}" "$manifest" "$work/east" district-2027 fees-east a b c alice 5 \
  approval-1 fenced-1 loss-1)
"$archive" plan "${plan[@]}" > "$work/control/ticket"
ticket=$(<"$work/control/ticket")
"$archive" claim "${plan[@]}" "$ticket" "${budget[@]}"
"$archive" restore "$work/east" alice 5 "$ticket" "${budget[@]}" "${site[@]}" "$book"
```

`plan` prints a digest of the decision, including the canonical workspace
and exact receipt. Save the reviewed inputs and digest durably before
`claim`. The example uses local files in `control` and assumes they
survive. A changed roster, owner, generation, receipt or path needs a new
review. `claim` requires an empty directory. If its answer is lost,
inspect the directory and use the same ticket. `restore` requires the
original `approved` record. It saves the checked image as `verified`.
There is still no voter in `east`.

## Check the new disk

```sh
mv "$work/store" "$work/offline"
mv "$work/control/winter.key" "$work/control/offline.key"
"$book" create "$work/east" "$ticket"
"$book" reopen "$work/east"
```

```text
fees at 3 to fees-east at 1
Local reply 7, total 9
```

The [seed operation][seed] checks the book from empty application state.
A starts alone and applies its own opening entry. It saves the application
at that new position, closes the voter and checks an ordinary reopen.
After both checks pass it publishes `east/seed`. A retry of 41 finds
Alice's saved reply. It leaves Bob's fee in the total.

If `create` loses its answer, inspect the workspace. Use
`"$book" resume "$work/east" "$ticket"` only for the same import. Leave an incomplete
store closed for review. Once A has started serving peers, reopen its
current directory on every restart. Never use the old vote, old roster
or source index to reset a voter.

The local check leaves the service closed. Before opening client routes,
promote two empty learners one at a time with fresh membership guards.
Require the final applied lists and the book on all three disks. Stop A,
check a fresh quorum read on B and C and return A on its own disk.
Reconcile payments, sessions, leases and external effects. Recheck the
operator's assignment before release. Measure downtime through client
availability with the approved redundancy.

Remove the disposable files after the drill:

```sh
rm -rf "$work"
```

## Check another application

Pass the absolute path of a trusted local program as `CHECK`. The worker
runs it directly with `check-raft-v1`, group, format, term, index, current
voter count and names, then old voter count and names. Each name takes
one argument. Read exactly one application's bytes from standard input
through EOF. Check schema, state, saved results and the expected cut.
Return zero only on acceptance. The worker discards both output streams.
Run the checker without external effects. A retry can run it again.
Protect the executable and its environment as part of the recovery host.

[book]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/examples/raft/book.cpp
[worker]: https://github.com/bringhurst/quorumkit/blob/master/tools/archive/worker.cpp
[seed]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/include/quorumkit/raft/seed.hpp
