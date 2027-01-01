---
slug: /explanation/voter-recovery
sidebar_label: Voters after a crash
---

# Who votes when the disk says “maybe”?

The north office is replacing the Registry's three voters, A, B and C,
with X, Y and Z. The leader (A) writes the joint list. The disk reports
an error during sync and the leader stops.

It's Monday morning. Which computers must be on for the north office
to win an election?

Open A's log. If the complete record survived, A needs a majority from
each list. If it vanished, A can campaign with the old list alone.
That's why the [write model][membership-write] needs the host to encode
the planned voters and recover complete records.

That leaves us with a funny situation. Two machines can agree on every
byte either one calls committed, and still disagree on who gets to vote.

## Draw a line after the last commit

```text
known to the proof       | might survive a failed write
old ... data ... data    | joint
old ... data ... joint   | final
```

How many pending configuration records can sit on the right? Try to
put `final` next to `joint` in the first row. To write `final`, the
leader must first commit the outstanding log. That moves `joint` to
the left. We can have at most one pending configuration.

[MembershipDrain][membership-drain] tracks this line. The proof can
remember it across restart even when a replica has to relearn commit.

Now give A and B different plans for the new machines. If they start
from the same committed prefix, both plans still need the old majority
to enter joint consensus. If they start from the same joint list, both
ways out need the new majority. [MembershipCampaign][membership-campaign]
compares the cuts on either side of that one pending change.

What if A has compacted its log since then?
[MembershipOverlap][membership-overlap] extends the comparison across
different snapshot cuts when the shared logical prefix covers both
commit boundaries. The [whole-history proof](./changing-voters.md)
explains when we get to assume that overlap.

## Inspect a stopped voter

A saves the sign with Steve on it. Then it writes Shirley and stops.
Which name is in the snapshot? How many bytes does the next entry use?

Start at the checkout root on Linux or macOS with the [native build
tools](../how-to/build-and-test.md), protobuf, zlib and uv. This example
runs one native voter. Its virtual clock jumps to the election deadline.
A can commit with its own vote. The application puts the latest name
on the sign and uses the same bytes in the snapshot.

```sh
work=$(mktemp -d)
cmake -S . -B "$work/build" -DQUORUMKIT_BUILD_RAFT_PEER=ON -DCMAKE_BUILD_TYPE=Release
cmake --build "$work/build" --parallel 4
cmake --install "$work/build" --prefix "$work/sdk"
lib=libquorumkit_native.so
if [ "$(uname)" = Darwin ]; then lib=libquorumkit_native.dylib; fi
export QUORUMKIT_NATIVE="$work/sdk/lib/$lib"
uv run --locked python - "$work/office" <<'PY'
import sys
from pathlib import Path
from quorumkit import raft

now = 0
sign = []
with raft.Peer(
    "registry", "a", Path(sys.argv[1]), bootstrap=["a"],
    clock_ms=lambda: now, apply=sign.append,
    snapshot_format="sign/1", prepare_restore=lambda image: lambda: sign.append(image),
) as voter:
    now = voter.status.deadline_ms
    voter.tick()
    voter.propose(voter.status.term, b"Steve")
    voter.snapshot(sign[-1].data)
    position = voter.propose(voter.status.term, b"Shirley")
    assert sign[-1].position == position and sign[-1].data == b"Shirley"
    print(sign[-1].data.decode(), "registry", position.term, position.index)
PY
"$work/sdk/bin/quorumkit-inspect-raft" "$work/office" registry a sign/1
```

Python prints `Shirley registry 2 3`. The opening entry took index 1. Steve took
index 2 and five state bytes. Shirley took index 3, seven bytes plus
a 24-byte header. Look for these two lines:

```text
snapshot_term=2 snapshot_index=2 state_bytes=5 format=match
first=3 last=3 live_bytes=31 overlap_bytes=0 tail_bytes=0
```

Pass the directory, expected group, voter and application format to
`quorumkit-inspect-raft`. Keep the directory in place during inspection.
The tool takes shared locks. A live writer makes the store unavailable.
It never repairs a short tail, changes a vote or removes an old segment.

`overlap_bytes` counts the hidden prefix in files that still hold live
entries. `obsolete_bytes` counts whole files below the first index.
`allocated_bytes` counts 512-byte blocks reported by the filesystem
for all segment files. It excludes the marker, image and vote. A short
record at the end of an open segment contributes to `tail_bytes`.

`other_names` counts directory entries outside the segment list and
`log_meta`. These include temporary files. The tool skips their contents
and omits their names and sizes. Check their ownership separately.
A malformed segment name such as `log_unrecognized` stops the scan.
Never delete a file just because the log starts at a later index.

| Exit | Status | Next step |
| --- | --- | --- |
| 0 | `valid` | The checked records agree with the expected identity and format. A retired voter stays closed. Validate the application on ordinary reopen. |
| 1 | `invalid` | Preserve the store. Check the identity, format and damaged records. |
| 2 | `incomplete` | Check missing files and short tails on a private copy before recovery. |
| 3 | `unavailable` | Check arguments, permissions and the current writer. |

## Can the application read the image?

Keep the stopped office and the same shell. The snapshot should hold
Steve. Shirley is still in the suffix. Pass an absolute path to a trusted
local decoder that checks the format, cut, voters and all five bytes:

```sh
cat > "$work/check-sign" <<'PY'
#!/usr/bin/env python3
# Check the single-voter sign at the approved cut.
import sys

expected = ["check-raft-v1", "registry", "sign/1", "2", "2", "1", "a", "0"]
if sys.argv[1:] != expected or sys.stdin.buffer.read(6) != b"Steve":
    sys.exit(1)
PY
chmod 700 "$work/check-sign"
inspect="$work/sdk/bin/quorumkit-inspect-raft"
"$inspect" "$work/office" registry a sign/1 verify "$work/check-sign"
```

Look for `application=accepted`. After `check-raft-v1` the checker gets
the group, application format, snapshot term and inclusive index. Each
of the two voter lists starts with its count. The second count here is
zero. The inspector sends only the state on standard input. It discards
the checker's output. Exit 0 accepts, 1 rejects and 2 reports missing
evidence. Other exits make the check unavailable. The checker runs as
your user. Use a read-only decoder from a trusted installation. Keep the
store stopped until the command finishes.

## Which records will Alice need on reopen?

Use the group, term and index from the application above. The second
`registry` in this command comes from Alice's receipt. The inspector
checks it against the expected group before reading the voter.

```sh
"$inspect" "$work/office" registry a sign/1 plan-recovery "$work/check-sign" registry 2 3
```

```text
receipt_term=2 receipt_index=3
required_first=3 required_last=3
receipt_position=suffix commit=unverified
```

The two ends include their records. Reopen needs just index 3 after the
image at index 2. The planner checks the term at the requested index.
A single disk cannot establish which later edits committed. The host
must authenticate the receipt and keep one history per group name. Let
Raft establish commitment and wait through the receipt before replying.
A fresh read also needs a quorum barrier.

Try the same term at index 4. Expect exit 2 and `missing-suffix`:

```sh
"$inspect" "$work/office" registry a sign/1 plan-recovery "$work/check-sign" registry 2 4 || test "$?" = 2
```

If the receipt names the snapshot position, the tool reports
`required_suffix=none`. A receipt before the cut needs earlier evidence
from the application or archive. A later receipt needs a continuous
suffix that normal recovery can keep. Preserve a short or conflicting
log and review it with the other voters. No plan starts a voter, creates
a replacement or authorizes a repair.

Remove this example's files when done:

```sh
unset QUORUMKIT_NATIVE
rm -rf "$work"
```

## Check the arithmetic at the disk boundary

- [MembershipLog][membership-log] scans decoded entries. Replace the prefix
  with a snapshot containing the voters **at its cut**. Scan the suffix.
  You should get the same active list.
- [MembershipStorage][membership-storage] traces an interrupted edit to
  the old receiver log or the sender's log when it sent the request.
  The voters through the old commit must agree.
- [Window][window] proves that `Native.commitWindow` returns the same
  index as a scan of the whole suffix. The C adapter checks term order
  and counts older entries on every call. A new leader can replace the
  suffix without changing its length.
- [MembershipCommit][membership-commit] connects `Native.commit_spec` to
  the boundary. Subtract the snapshot index from the absolute commit
  index. Check the term window and each durable match. These storage
  lemmas use fixed-voter histories for the underlying votes and writes.

Try `--competing` to [crash during two competing changes](/compat/braft/simulation).
The simulator also records what clients asked for and what they got
back. Even if the voters sort themselves out, [can we explain every
answer](./client-history.md)?

[membership-write]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Membership/MembershipWrite.lean
[membership-drain]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Membership/MembershipDrain.lean
[membership-campaign]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Membership/MembershipCampaign.lean
[membership-overlap]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Membership/MembershipOverlap.lean
[membership-log]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Membership/MembershipLog.lean
[membership-storage]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Membership/MembershipStorage.lean
[window]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Commit/Window.lean
[membership-commit]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Membership/MembershipCommit.lean
