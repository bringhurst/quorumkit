---
sidebar_label: Recover a lost append reply
description: Follow one request through a coordinator crash, a segment roll and a read across two segments.
---

# Did Alice append the correction twice?

Dave inspected goose 1042. Alice corrects the name on the file to
Steve. The north office computer saves the correction and loses the
reply. The office changes writers before Alice can try again at the
front desk. Where should Bob resume his audit?

Log 7 records changes to the file. Request 41 opened it. Request 42
carries the correction. Request 43 records the next change. Give each
request a short payload so Bob can check every byte. One byte of the
correction is zero.

## Take the recording to Bob

Start at the checkout root on Linux or macOS with
[Elan](https://github.com/leanprover/elan), CMake 3.24 or newer, a C11
compiler and a C++20 compiler. Install the SDK and move it. Build the
[C++ host][host] outside the checkout. Keep this shell open.

```sh
work=$(mktemp -d)
cmake -S . -B "$work/native" -DBUILD_TESTING=OFF -DCMAKE_INSTALL_LIBDIR=lib
cmake --build "$work/native" --parallel 4
cmake --install "$work/native" --prefix "$work/install"
mv "$work/install" "$work/sdk"
cp -R api/cpp/examples/history "$work/example"
cmake -S "$work/example" -B "$work/run" -DCMAKE_PREFIX_PATH="$work/sdk"
cmake --build "$work/run" --target lost_reply
"$work/run/lost_reply" > "$work/append.events"
```

The host runs three simulated disks for each segment. It assigns each
event a number, passes the completed recording to `CheckHistory`,
prints `ok` on standard error and exits. Bob can take the file to any
machine with the [SDK](../how-to/package.md). The checker reads only
standard input.

```sh
check="$work/sdk/bin/quorumkit-check-history"
"$check" < "$work/append.events"
grep -E ' (save|lost|reply|record|expired) ' "$work/append.events"
```

```text
ok
11 save 41 7 0
12 reply 41 7 0
22 save 42 7 1
23 lost 42
35 reply 42 7 1
45 save 43 7 2
46 reply 43 7 2
49 record 1 42 42 0 255
50 record 2 43 43
52 expired 7 1 2
55 record 2 43 43
```

At event 22 the partition group saves request 42 at offset 1. The
service keeps the ID, bytes and position for the life of this log.
At event 35 Alice gets the same position on a new connection. Only
three records used an offset.

Bob's checkpoint names the next unread offset, 1. He reads `42 0 255`
from the archive and `43` from the front desk. At event 52 he asks for
offset 1 again. That record has expired. He can still read 43 at the
new log start, 2. [Follow the checkpoint through a split](transfer.md#where-does-bob-resume-after-a-merge).

## Who can open the next segment?

Look at events 24 through 33. The metadata group saves the intent to
change writers. Disk 3 saves its fence. The coordinator crashes. Its
successor reads the intent and asks disk 3 for a new report. It
publishes a seal of length 2 and links segment 1 at log offset 2.
The new writer ignores an old acknowledgment. Disk 3 rejects a write
from the old writer. [Move the crash](seal.md#who-finishes-an-interrupted-roll)
and check which decision survived.

## Find the first bad observation

Can the writer commit without disk 3? Let disk 1 repeat its
acknowledgment. Ask what happens if disk 3 acknowledges a write it
never flushed, then try the commit without that acknowledgment.

```sh
file="$work/append.events"
head -n 18 "$file" > "$work/early"
printf '%s\n' '19 ack 0 1 2' >> "$work/early"
cp "$work/early" "$work/skipped"
printf '%s\n' '20 ack 0 3 2' '21 end' >> "$work/early"
printf '%s\n' '20 commit 0 2' '21 end' >> "$work/skipped"
"$check" < "$work/early" || test "$?" = 1
"$check" < "$work/skipped" || test "$?" = 1
awk 'NR != 19' "$file" | "$check" || test "$?" = 2
```

```text
event 20: ACK without flush
event 20: missing ACK from replica 3
incomplete: missing event 19
```

In the last run Bob lost the observation itself. Keep the source
numbers so the checker sees the gap. Try changing a byte, moving the
reply or activating a writer before the link:

```sh
awk 'NR == 49 {$NF = 254} {print}' "$file" | "$check" || test "$?" = 1
awk 'NR == 35 {$NF = 2} {print}' "$file" | "$check" || test "$?" = 1
awk 'NR == 30 {$0 = "30 activate 1 2"} {print}' "$file" | "$check" || test "$?" = 1
```

```text
event 49: record disagrees
event 35: reply changed position
event 30: writer before link
```

## Can the archive delete the old copy?

The Registry keeps two copies of each sealed segment on different
machines. Copy 30 has replaced copy 10. Bob has just checked copies 20
and 30 when host 2 loses power. Can he use its last report after it
restarts?

Try this in the same shell. Log 8, segment 3 has a two-byte seal, `0 255`.
The directory starts at revision 4. Each `member` names a disk and its
host. Publishing the spare advances the revision to 5. Retiring copy 10
advances it to 6.

```sh
repair="$work/repair.events"
cat > "$repair" <<'EOF'
1 copies 8 3 4 2 0 255
2 member 10 1
3 member 20 2
4 inventory 4 30 3 0 255
5 publish 4 30 3
6 inventory 5 20 2 0 255
7 inventory 5 30 3 0 255
8 retire 5 10 1
9 inventory 6 20 2 0 255
10 inventory 6 30 3 0 255
11 down 2
12 up 2
13 inventory 6 20 2 0 255
14 delete 6 10 1 0 0
15 end
EOF
"$check" < "$repair"
awk 'NR == 13 {$0 = "13 inventory 6 30 3 0 255"} {print}' "$repair" | "$check" || test "$?" = 1
awk 'NR == 13 {$5 = 4} {print}' "$repair" | "$check" || test "$?" = 1
awk 'NR != 13' "$repair" | "$check" || test "$?" = 2
```

```text
ok
event 14: unsafe deletion
event 13: copy changed host
incomplete: missing event 13
```

The second run gives Bob two reports from host 3. He needs a fresh
reading from host 2. The third run puts disk 20 on host 4. Each disk ID
names one host throughout the recording. A replacement disk needs a new
ID even at the same address. The last run loses the observation itself.

Start `copies` with the log ID, segment number, directory revision,
required copy count and all bytes of the sealed file. Record exactly
that many initial members. Each `inventory` gives the revision, disk,
host and bytes read from disk. `down` and `up` name one host.

Record `publish`, `retire` and `delete` with the revision, disk and host.
On `delete`, also record the number of readers and repairs using that
file. Both counts must be zero. Check the disk ID, revision, open files
and surviving copies under the same lock as deletion. Keep the verified
files intact through the operation.

[The model](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/History/Reclamation.lean)
counts readable files after deletion. [The checker](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/HistoryChecks/Proofs/Repair.lean)
finds the retirement and a current inventory row for each surviving copy.
Both use the [same placement and data contract](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Specification/Replicas.lean).
The recorder must identify the committed seal, directory and actual hosts.
This check covers one replacement in a live segment.

## Compare the two hosts

Run the [Lean example][model] on the same requests. `cmp` should print
nothing. Remove the temporary directory when you finish.

```sh
lake build QuorumKit.SegmentedLog.History
lake env lean --run lean/examples/segmented-log/LostReply.lean > "$work/model.events"
cmp "$work/model.events" "$file"
rm -r "$work"
```

Both hosts emit 56 events on this schedule. A [separate reader][compare]
rebuilds each disk from the flushes and compares the bytes Bob saw.
[The checker][checker] assumes a complete ordered recording, authenticated
sources and one append at a time. The [host proof](evidence.md#what-if-the-application-callback-never-ran)
covers the Lean worker's storage and callback rules. Checking another
service requires its own mapping from real events to the recording.

## Can an old callback finish a new save?

The archive starts job 1 to save Alice's correction. It loses power.
The group resends the command after restart. The archive calls this
save job 1 too. Now the first job reports success. Which slot can Bob
read?

Run the [archive worker][archive] from the checkout root:

```sh
lake build QuorumKit.SegmentedLog.History.Synced
lake env lean --run lean/examples/segmented-log/Archive.lean
```

```text
old callback: disk 1, applied 1
new callback: disk 2, applied 1
snapshot 1: applied 2, request 42 at (7, 1)
snapshot 2: applied 2, request 42 at (7, 1)
```

Bob's local copy still ends at slot 1. The [worker][worker] gives each
open a new number. Job `(1, 1)` cannot complete job `(2, 1)`. After the
second save, cut power before application. On restart the archive applies
slot 2 from disk. It takes a snapshot and loses power again just after
the rename. Either manifest recovers Alice's position.

[Dispatch.duplicate][tickets] shows why a second notification for a
finished job has no effect. [Dispatch.project][dispatch] maps each
accepted input to a partition event and drops stale notifications.

[Dispatch.synced_append][synced] follows both deliveries and the crash
between them. The second packet identifies the frame and the writer
whose acknowledgments cover it. The disk callback carries just a ticket.
`Worker.after_sync` follows that frame through application or restart.
Every later idle worker can answer Alice's retry.

The host must route notifications to the right partition and check the
group decision when a packet arrives. Keep tickets unique across restarts.
Stop before a counter wraps. Wait for old writes to stop changing the disk
before reopening it. Their notifications can arrive later.

[archive]: https://github.com/bringhurst/quorumkit/blob/master/lean/examples/segmented-log/Archive.lean
[worker]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/Callbacks.lean
[dispatch]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/History/Callbacks.lean
[tickets]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/History/Tickets.lean
[synced]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/History/Synced.lean
[host]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/examples/history/lost_reply.cpp
[model]: https://github.com/bringhurst/quorumkit/blob/master/lean/examples/segmented-log/LostReply.lean
[compare]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/storage/test_lost_reply.py
[checker]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/HistoryChecks/AppendTrace.lean
