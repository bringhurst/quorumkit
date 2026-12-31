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
  -DQUORUMKIT_BUILD_RAFT_PEER=ON -DQUORUMKIT_BUILD_BACKUP=ON \
  -DQUORUMKIT_BUILD_TRANSPORT=ON
cmake --build "$work/build" --parallel 4
cmake --install "$work/build" --prefix "$work/stage"
mv "$work/stage" "$work/sdk"
cmake -S api/cpp/examples/raft -B "$work/client" -DCMAKE_PREFIX_PATH="$work/sdk"
cmake --build "$work/client" --target book_cpp handoff_cpp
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

## Add two empty offices

Continue in the same shell. This part of the drill assumes no process
fails during a promotion. Check the assignment before starting A and
before authorizing C. A opens the published seed once. B and C start
empty. No process has the archive path or recovery key. The [three
processes][handoff] serve only their peers over TLS. They never accept a
client call. Use these keys only on this machine for this drill.

```sh
handoff="$work/client/handoff_cpp"
keys="$work/keys"
signals="$work/signals"
mkdir "$keys" "$signals"
(
  cd "$keys"
  for voter in a b c; do
    mkdir "$voter"
    openssl req -new -x509 -newkey ML-DSA-65 -noenc -days 1 \
      -subj "/CN=$voter" -addext basicConstraints=CA:FALSE \
      -keyout "$voter/identity.key" -out "$voter.pem"
  done
  printf '%s\n' '127.0.0.1 17401 a.pem a' '127.0.0.1 17402 b.pem b' \
    '127.0.0.1 17403 c.pem c' > peers
  for voter in a b c; do
    cp peers a.pem b.pem c.pem "$voter/"
  done
)
```

Change any busy port before copying `peers`. Each voter runs while its
file in `signals` exists. Use a local pipe to read one line from a voter
at a time. `next` gives the office 30 seconds to report a result. The
pipe carries the output of the example. All replication goes over TLS.

```sh
mkfifo "$signals/answers"
exec 3<> "$signals/answers"
next() {
  local result
  read -r -t 30 result <&3
  printf '%s\n' "$result"
}
touch "$signals/a" "$signals/b" "$signals/c"
trap 'rm -f "$signals/a" "$signals/b" "$signals/c"' EXIT
"$handoff" join b "$work/log-b" "$keys/b" "$signals" >&3 &
b=$!
"$handoff" join c "$work/log-c" "$keys/c" "$signals" >&3 &
c=$!
"$handoff" grow a "$work/east/seed" "$keys/a" "$signals" >&3 &
a=$!
next
```

Expect `b ready at 4, total 9`. A won the election in term 3 and
committed its opening entry at index 2. It read `[a]` from the quorum
and passed that view to `AddVoter`. B installed the book. The joint
entry occupies index 3 and the final list `[a,b]` occupies index 4.
B checks that it applied `(3,4)` before printing. Both votes now count
toward every majority. Losing B here stops the change.

```sh
touch "$signals/add-c"
next
next
next
```

Look for `a`, `b` and `c` each reporting `ready at 6, total 9`, in any
order. A checked the first change receipt and took a new membership read
before adding C. It checked the second receipt and the final applied list
`[a,b,c]`. B and C checked position `(3,6)`.

Stop if a command fails. Keep the stores, membership receipts and
operator records. Never repeat `grow` to replace a lost reply. Inspect
fresh membership and application state. Let Raft finish a joint change.
Every voter with a disk must reopen its own directory. Keep clients and
automatic effects off throughout the investigation.

## Stop A before reading 9

```sh
rm "$signals/a"
wait "$a"
touch "$signals/handoff"
next
next
next
```

B or C wins. Expect `quorum read 9` from the new leader. It checks
`[a,b,c]` and finishes a read with both surviving voters. In this
disposable drill only, it charges 1 on request 43. Both voters print
`reply 7, total 10` for Alice's retry. A is still off.

```sh
touch "$signals/a"
"$handoff" return a "$work/east/seed" "$keys/a" "$signals" >&3 &
a=$!
next
```

Expect `a reply 7, total 10`. Let each voter take a local snapshot and
print `saved 10`. Then stop all three.

```sh
touch "$signals/snapshot"
next
next
next
rm "$signals/a" "$signals/b" "$signals/c"
wait "$a"
wait "$b"
wait "$c"
```

## Reopen all three disks

Each process starts with an empty book. Expect one leader to report
`quorum read 10` after it checks the roster and the new read ticket.

```sh
touch "$signals/a" "$signals/b" "$signals/c"
"$handoff" restart a "$work/east/seed" "$keys/a" "$signals" >&3 &
a=$!
"$handoff" restart b "$work/log-b" "$keys/b" "$signals" >&3 &
b=$!
"$handoff" restart c "$work/log-c" "$keys/c" "$signals" >&3 &
c=$!
next
rm "$signals/a" "$signals/b" "$signals/c"
wait "$a"
wait "$b"
wait "$c"
trap - EXIT
exec 3>&-
```

These results cover one machine with disposable keys and no client
traffic. In a real recovery keep the old backup on hold until the new
instance has its own verified copy at an independent site.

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
[handoff]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/examples/raft/handoff.cpp
[worker]: https://github.com/bringhurst/quorumkit/blob/master/tools/archive/worker.cpp
[seed]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/include/quorumkit/raft/seed.hpp
