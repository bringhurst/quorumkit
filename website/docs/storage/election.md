---
sidebar_label: Elect a replica and check the log
description: Compare two replication rules and find the first conflicting record after an election.
---

# Can the archive take over file 1042?

Three computers at the National Goose Registry keep a log of edits to
file 1042. Dave inspected the goose. His name belongs in the next box.
Alice changes the goose's name from Dave to Steve and loses the reply.
Can Bob find out which name the Registry saved?

Log 7 records the names entered on this file. Offsets start at zero.
The **high watermark** is the first offset past the committed records.
All three disks have Dave at offset 0. The archive computer led the
group when someone copied Shirley from file 1043. Only the archive
saved that change. The high watermark is still 1.

The metadata group elects the north office computer and takes the archive
out of the **in-sync set**. Each member of that set has the committed
prefix on disk. The north and south offices can now try Alice's correction.

| Rule | Who has to save Steve? | What happens to the write? |
| --- | --- | --- |
| Full replication | All three assigned replicas | The north office refuses the write until the archive rejoins. |
| In-sync set, minimum two | Every member of the current set, with at least two members | Both offices save Steve. The high watermark advances to 2. |

Each rule checks the set when the leader takes the request and again
when it counts the replies. A fetch puts records in memory. A sync puts
them on disk. Only then can that replica acknowledge them.

## Run both rules

Start at the checkout root on Linux or macOS with
[Elan](https://github.com/leanprover/elan), CMake 3.24 or newer, a C11
compiler and a C++20 compiler. Build the SDK and copy the
[example](https://github.com/bringhurst/quorumkit/blob/master/api/cpp/examples/history/election.cpp)
out of the checkout. Keep the same shell for the commands below.

```sh
work=$(mktemp -d)
cmake -S . -B "$work/native" -DBUILD_TESTING=OFF -DCMAKE_INSTALL_LIBDIR=lib
cmake --build "$work/native" --parallel 4
cmake --install "$work/native" --prefix "$work/sdk"
cp -R api/cpp/examples/history "$work/example"
cmake -S "$work/example" -B "$work/run" -DCMAKE_PREFIX_PATH="$work/sdk"
cmake --build "$work/run"
```

Let the north office lose power before Alice hears back. The south office
computer takes over. The program compares the two readings with the C++
SDK. It writes the result to standard error and the records to standard
output. Save those for Bob.

```sh
"$work/run/election" all > "$work/all.log"
"$work/run/election" in-sync > "$work/pair.log"
"$work/run/election" stale > "$work/stale.log"
```

```text
Matching records: 1
Matching records: 2
Offset 1: Steve or Shirley?
```

The last run lets the archive take over with a high watermark of 2.
Its disk has two records, just like the south office disk. Bob gets
Shirley. To rejoin safely, the archive must truncate the divergent
suffix, fetch Steve and sync the new bytes. The metadata group can then
add it to the in-sync set. Only an existing member can win an election.

## Can the archive rejoin after a crash?

Keep Dave. Drop Shirley and fetch the rest from the north office.
This time the north office has also queued Gus at offset 2. The archive
gets both Steve and Gus, then loses power before it syncs. After restart
its disk has only Dave. Can the archive lead now?

```sh
"$work/run/election" repair > "$work/repair.log"
```

```text
Matching records: 2
```

After restart the archive must fetch both records again and sync them.
The metadata group adds the archive to the in-sync set. The north
office loses power. The archive wins the election with three records on
disk. Bob still sees just Dave and Steve. The high watermark is 2.

## Check Bob's recording

The program has exited. The checker needs only the recording. Try it on
all four files. A conflict exits with status 1.

```sh
check="$work/sdk/bin/quorumkit-check-log"
"$check" < "$work/all.log"
"$check" < "$work/pair.log"
"$check" < "$work/stale.log" || test "$?" = 1
"$check" < "$work/repair.log"
```

```text
agree on [0,1)
agree on [0,2)
conflict at offset 1: reader 10 = 5374657665, reader 20 = 536869726c6579
agree on [0,2)
```

Reader 10 saw Steve. Reader 20 saw Shirley. To check your own service,
write two lines in this format. Each starts with the log ID, reader ID
and starting offset as unsigned decimal integers. Put any earlier records
before `|` and the records starting at that offset after it. Write each
record as hex, two digits per byte. Use `-` for an empty record.

```sh
printf '7 10 0 | 44617665 5374657665\n7 20 0 | 44617665\n' | "$check"
printf '7 10 0 | 44617665 5374657665\n7 20 1 | 5374657665\n' | "$check" || test "$?" = 2
printf '7 10 0 | 44617665 5374657665\n7 20 1 44617665 | 5374657665\n' | "$check"
```

```text
agree on [0,1)
incomplete: reader 20 needs [0,1)
agree on [0,2)
```

Bob's first reading ends after Dave. Agreement covers just that one
position. A [read barrier](terms.md) can tell him how far to read for
a current answer. His next reading starts at offset 1 after compaction.
He needs his own trusted record at offset 0. Copying Alice's first record
into the gap could hide a conflict. The last line restores Bob's copy.

Status 0 means agreement, 1 a conflict and 2 a missing prefix. Status 3
means the check failed to run. Check the diagnostic for malformed input
or two different log IDs.

## What does the proof cover?

The model covers crashes and lost replies. A restart preserves synced
bytes. The proof assumes one metadata decision per epoch and needs no
clock. A new leader must return the same bytes at each committed offset.
The host must still reach a metadata quorum to elect that leader.

Run the [Lean example](https://github.com/bringhurst/quorumkit/blob/master/lean/examples/segmented-log/Election.lean)
from the checkout root. The two lists show the records before and after
the election.

```sh
lake build HistoryTests.Replication
lake env lean --run lean/examples/segmented-log/Election.lean
```

```text
all: Dave | Dave
in-sync: Dave Steve | Dave Steve
stale: Dave Steve | Dave Shirley
repair: Dave Steve | Dave Steve
```

| Question | Evidence | What the host must do |
| --- | --- | --- |
| Who can lead? | [decision and fenced][proof] use the consensus contract for each metadata change. | Order changes, advance the epoch on each one and fence the old leader at every disk. |
| Can an election lose Steve? | [Run.read and Run.agreement][proof] follow the [replication rules][rules] through any number of steps. | Preserve synced bytes and the high watermark across restarts. Authenticate each acknowledgment. |
| Did these two readers disagree? | [check_iff and conflict][checker] connect the comparison to [prefix agreement][contract]. | Record the committed bytes in order from one log. Keep the record boundaries. |
| Can a repaired follower lead? | [Run.repaired][rejoin] constructs the repair and election that preserve the committed prefix. | Keep a shared prefix or fetch from zero. Run each disk step in the same epoch. The metadata quorum must decide the new set and the election. |
| Does the example match the model? | [Replay][replay] compares both decoded lists on these four schedules. | A proof about another implementation needs a mapping from its operations to the model steps. |

[Run.can_elect and Run.takeover][availability] show when a metadata
decision can put a new leader in office. One online member of the old
in-sync set can serve this read. Losing every eligible disk leaves the
group unable to elect a leader. The metadata quorum must still agree
on the change and the new leader must apply it.

Try [all eight sets of failed disks][failures] in `HistoryTests.Replication`.
The archive cannot win even if both offices lose power. In `slow`, all
three disks belong to the in-sync set. Two have synced. Can the leader
advance the high watermark with a minimum of two? [can_advance][availability]
requires a reply from every member. The leader must wait for the third
sync or for a metadata decision to remove that disk.

[Compare the readings](readings.md) with [C][c], [C++][cpp], [Java][java],
[Python][python] and [Rust][rust]. The election policies here are models
for experiments. [Storage evidence](evidence.md) lists the other checks.

When Bob has finished with the recordings, remove the temporary SDK,
program and logs with `rm -rf "$work"`.

[proof]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/History/Replication.lean
[rules]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/Replication.lean
[availability]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/History/Availability.lean
[rejoin]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/History/Rejoin.lean
[failures]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Replication.lean
[checker]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/HistoryChecks/Proofs/Native.lean
[contract]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Specification/ReplicatedLog.lean
[replay]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/storage/test_election.py
[c]: https://github.com/bringhurst/quorumkit/blob/master/tests/c/history/log.c
[cpp]: https://github.com/bringhurst/quorumkit/blob/master/tests/cpp/history/log.cpp
[java]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/test/java/org/quorumkit/history/LogReadingTest.java
[python]: https://github.com/bringhurst/quorumkit/blob/master/api/python/tests/test_log_history.py
[rust]: https://github.com/bringhurst/quorumkit/blob/master/api/rust/tests/history.rs
